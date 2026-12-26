// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

using System.Collections.Concurrent;
using System.Net;
using System.Text.RegularExpressions;
using FluentAssertions;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.AspNetCore.HttpOverrides;
using Microsoft.Extensions.FileProviders;
using Microsoft.Extensions.Hosting;
using WeAmp.PageSpeed.AspNetCore.DependencyInjection;
using WeAmp.PageSpeed.AspNetCore.Internal;
using Xunit;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

/// <summary>
/// Live tests of the requests the optimizer itself makes to the app for a file
/// it rewrites: the app sees them from the address 224.0.0.0, never as a local
/// request, so a rule by client address also holds for the rewritten URL.
/// </summary>
public partial class InverseModeIntegrationTests
{
    /// <summary>
    /// A page with one stylesheet, /local/style.css. With <paramref name="localOnly"/>
    /// the app serves the stylesheet to loopback clients only. Every address the app
    /// saw asking for the stylesheet is added to <paramref name="seen"/>.
    /// </summary>
    private static async Task<IHost> StartStylesheetHostAsync(
        int port, bool localOnly, bool forwardedHeaders, IPAddress? knownProxy, ConcurrentQueue<string> seen)
    {
        var builder = Host.CreateDefaultBuilder()
            .ConfigureWebHostDefaults(web =>
            {
                web.UseKestrel();
                web.ConfigureServices(services => services.AddPageSpeedInverse(o =>
                {
                    o.Sidecar.ListenPort = port;
                    o.EnabledFilters = "rewrite_css";
                    o.DisabledFilters = "inline_css,prioritize_critical_css";
                    TestTimeouts.Apply(o.Sidecar);
                }));
                web.Configure(app =>
                {
                    app.UsePageSpeed();
                    if (forwardedHeaders)
                    {
                        var options = new ForwardedHeadersOptions
                        {
                            ForwardedHeaders = ForwardedHeaders.XForwardedFor
                                | ForwardedHeaders.XForwardedProto | ForwardedHeaders.XForwardedHost,
                        };
                        if (knownProxy is not null) options.KnownProxies.Add(knownProxy);
                        app.UseForwardedHeaders(options);
                    }
                    app.Run(async context =>
                    {
                        if (context.Request.Path != "/local/style.css")
                        {
                            context.Response.ContentType = "text/html";
                            await context.Response.WriteAsync(
                                "<!DOCTYPE html><html><head><link rel=\"stylesheet\" href=\"/local/style.css\">" +
                                "</head><body><p>page</p></body></html>");
                            return;
                        }
                        var remote = context.Connection.RemoteIpAddress;
                        seen.Enqueue(remote?.ToString() ?? "none");
                        if (localOnly && !(remote is not null && IPAddress.IsLoopback(remote)))
                        {
                            context.Response.StatusCode = StatusCodes.Status403Forbidden;
                            return;
                        }
                        context.Response.Headers.CacheControl = "public, max-age=600";
                        context.Response.ContentType = "text/css";
                        await context.Response.WriteAsync("body  {  color : #333 ;  }\n");
                    });
                });
            });

        var host = builder.Build();
        await host.StartAsync();
        return host;
    }

    /// <summary>Asks for the page until it names the rewritten stylesheet; returns that path, or null.</summary>
    private static async Task<string?> RewrittenStylesheetPathAsync(
        HttpClient client, string baseUrl, (string Name, string Value)[] headers)
    {
        for (var i = 0; i < 60; i++)
        {
            if (i > 0) await Task.Delay(250);
            using var page = await SendAsync(client, baseUrl + "/", headers);
            var m = Regex.Match(await page.Content.ReadAsStringAsync(), @"href=""([^""]+\.pagespeed\.[^""]+)""");
            if (m.Success) return new Uri(new Uri(baseUrl + "/"), m.Groups[1].Value).AbsolutePath;
        }
        return null;
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_OwnFetch_RewrittenUrlKeepsTheRuleByAddress(bool forwardedHeaders)
    {
        if (SkipUnlessLiveNginx()) return;
        var own = OwnAddress(false);
        if (own is null)
        {
            _output.WriteLine("SKIP no IPv4 address of this machine to send from");
            return;
        }
        using var client = NewViewClient();

        // The rewritten path of the stylesheet, from an app that serves it to everyone.
        var openPort = EphemeralLoopbackPort.Allocate();
        using var open = await StartStylesheetHostAsync(openPort, false, forwardedHeaders, null, new ConcurrentQueue<string>());
        var path = await RewrittenStylesheetPathAsync(client, $"http://{own}:{openPort}", NoHeaders);
        path.Should().NotBeNull("the stylesheet of the app without a rule is rewritten");
        await open.StopAsync();

        // The app that serves the stylesheet to local requests only.
        var port = EphemeralLoopbackPort.Allocate();
        var seen = new ConcurrentQueue<string>();
        using var host = await StartStylesheetHostAsync(port, true, forwardedHeaders, null, seen);
        using var direct = await client.GetAsync($"http://{own}:{port}/local/style.css");
        using var rewritten = await client.GetAsync($"http://{own}:{port}{path}");
        var body = await rewritten.Content.ReadAsStringAsync();
        _output.WriteLine($"{path}: direct {(int)direct.StatusCode}, rewritten {(int)rewritten.StatusCode}, " +
            $"the app saw the stylesheet asked for by: {string.Join(", ", seen)}");

        direct.StatusCode.Should().Be(HttpStatusCode.Forbidden, "the visitor is not a local client");
        rewritten.StatusCode.Should().NotBe(HttpStatusCode.OK, "the rewritten URL gives no more than the plain one");
        body.Should().NotContain("#333");
        seen.Should().NotContain(a => IPAddress.IsLoopback(IPAddress.Parse(a)),
            "the optimizer's own request is not a local request");

        await host.StopAsync();
    }

    [Fact]
    public async Task S1_OwnFetch_StylesheetIsStillRewrittenBehindAListedProxy()
    {
        if (SkipUnlessLiveNginx()) return;
        var own = OwnAddress(false);
        if (own is null)
        {
            _output.WriteLine("SKIP no IPv4 address of this machine to send from");
            return;
        }

        // No rule by address: this machine's own address plays the listed front proxy.
        var port = EphemeralLoopbackPort.Allocate();
        var seen = new ConcurrentQueue<string>();
        using var host = await StartStylesheetHostAsync(port, false, true, own, seen);
        using var client = NewViewClient();
        var proxyHeaders = new[] { ("X-Forwarded-For", "203.0.113.9"), ("X-Forwarded-Host", "shop.example.test") };
        var path = await RewrittenStylesheetPathAsync(client, $"http://{own}:{port}", proxyHeaders);
        _output.WriteLine($"{path}: the app saw the stylesheet asked for by: {string.Join(", ", seen)}");

        path.Should().NotBeNull("the page names the rewritten stylesheet");
        using var rewritten = await SendAsync(client, $"http://{own}:{port}{path}", proxyHeaders);
        rewritten.StatusCode.Should().Be(HttpStatusCode.OK);
        (await rewritten.Content.ReadAsStringAsync()).Should().Contain("body{color:#333}");
        seen.Should().Contain("224.0.0.0", "the app sees the optimizer's own request from its own address");

        await host.StopAsync();
    }

    /// <summary>
    /// The app serves its static files to loopback clients only, and sends them with
    /// a Cache-Control header, as the README shows it. After the visitors it admits,
    /// the app itself still answers the one it refuses.
    /// </summary>
    [Theory]
    [InlineData("private")]
    [InlineData("no-store")]
    public async Task S1_StaticFileForSomeAddresses_IsNotShared(string cacheControl)
    {
        if (SkipUnlessLiveNginx()) return;
        var own = OwnAddress(false);
        if (own is null)
        {
            _output.WriteLine("SKIP no IPv4 address of this machine to send from");
            return;
        }

        var root = Directory.CreateTempSubdirectory("pagespeed-static-").FullName;
        await File.WriteAllTextAsync(Path.Combine(root, "style.css"), "body  {  color : #333 ;  }\n");
        var port = EphemeralLoopbackPort.Allocate();
        var refused = 0;
        using var host = Host.CreateDefaultBuilder()
            .ConfigureWebHostDefaults(web =>
            {
                web.UseKestrel();
                web.ConfigureServices(services => services.AddPageSpeedInverse(o =>
                {
                    o.Sidecar.ListenPort = port;
                    TestTimeouts.Apply(o.Sidecar);
                }));
                web.Configure(app =>
                {
                    app.UsePageSpeed();
                    app.Use(async (context, next) =>
                    {
                        if (context.Connection.RemoteIpAddress is { } address && IPAddress.IsLoopback(address))
                        {
                            await next(context);
                            return;
                        }
                        Interlocked.Increment(ref refused);
                        context.Response.StatusCode = StatusCodes.Status403Forbidden;
                    });
                    app.UseStaticFiles(new StaticFileOptions
                    {
                        FileProvider = new PhysicalFileProvider(root),
                        OnPrepareResponse = context =>
                            context.Context.Response.Headers.CacheControl = cacheControl,
                    });
                });
            })
            .Build();
        await host.StartAsync();
        try
        {
            using var client = NewViewClient();
            async Task<HttpResponseMessage> GetAsync(string address)
            {
                using var request = new HttpRequestMessage(HttpMethod.Get, $"http://{address}:{port}/style.css");
                request.Headers.Host = "shop.example.test";
                return await client.SendAsync(request);
            }

            for (var i = 0; i < 8; i++)
            {
                using var admitted = await GetAsync("127.0.0.1");
                admitted.StatusCode.Should().Be(HttpStatusCode.OK);
                (await admitted.Content.ReadAsStringAsync()).Should().Contain("#333");
                admitted.Headers.CacheControl!.ToString().Should().Contain(cacheControl);
                await Task.Delay(250);
            }

            refused = 0;
            using var other = await GetAsync(own.ToString());
            _output.WriteLine($"Cache-Control {cacheControl}: the other visitor got {(int)other.StatusCode}");
            other.StatusCode.Should().Be(HttpStatusCode.Forbidden);
            (await other.Content.ReadAsStringAsync()).Should().NotContain("#333");
            refused.Should().Be(1, "the app answers that visitor itself");
        }
        finally
        {
            await host.StopAsync();
            Directory.Delete(root, recursive: true);
        }
    }
}
