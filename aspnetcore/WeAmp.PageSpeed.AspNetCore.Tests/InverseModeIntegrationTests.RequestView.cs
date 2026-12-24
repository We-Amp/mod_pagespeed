// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using FluentAssertions;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.AspNetCore.HttpOverrides;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Hosting;
using WeAmp.PageSpeed.AspNetCore.DependencyInjection;
using WeAmp.PageSpeed.AspNetCore.Internal;
using Xunit;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

/// <summary>
/// Live tests of what the app sees of a request: the client address, the scheme,
/// the host and the forwarded headers. One app is started without the package and
/// one with it; each request is sent to the first, to an excluded path of the
/// second (not optimized) and to an ordinary path of the second (optimized). The
/// three views must be the same.
/// </summary>
public partial class InverseModeIntegrationTests
{
    private const string ViewHeader = "X-Test-View";
    private const string InternalSeenHeader = "X-Test-Internal-Seen";

    /// <summary>An address of this machine that is not loopback, or null.</summary>
    private static IPAddress? OwnAddress(bool ipv6) =>
        NetworkInterface.GetAllNetworkInterfaces()
            .Where(n => n.OperationalStatus == OperationalStatus.Up
                && n.NetworkInterfaceType != NetworkInterfaceType.Loopback)
            .SelectMany(n => n.GetIPProperties().UnicastAddresses)
            .Select(u => u.Address)
            .FirstOrDefault(a =>
                a.AddressFamily == (ipv6 ? AddressFamily.InterNetworkV6 : AddressFamily.InterNetwork)
                && !IPAddress.IsLoopback(a) && !a.IsIPv6LinkLocal);

    private static X509Certificate2 NewCertificate()
    {
        using var key = RSA.Create(2048);
        var request = new CertificateRequest("CN=localhost", key, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1);
        return request.CreateSelfSigned(DateTimeOffset.UtcNow.AddDays(-1), DateTimeOffset.UtcNow.AddDays(1));
    }

    /// <summary>
    /// An app that reports its view of each request in a response header, with two
    /// rules by client address: <c>/local-only</c> (loopback clients) and
    /// <c>/office-only</c> (the one address in <paramref name="office"/>).
    /// </summary>
    private static async Task<IHost> StartViewHostAsync(
        int port, bool package, bool ipv6, bool forwardedHeaders, IPAddress? knownProxy, IPAddress? office,
        X509Certificate2? certificate, bool forwardedHeadersFirst = false)
    {
        // The package binds the public port itself by default. With IPv6 or TLS
        // the app binds it, as it does without the package.
        var ownListener = !package || ipv6 || certificate is not null;
        var builder = Host.CreateDefaultBuilder()
            .ConfigureWebHostDefaults(web =>
            {
                web.UseKestrel(kestrel =>
                {
                    if (!ownListener) return;
                    kestrel.Listen(ipv6 ? IPAddress.IPv6Any : IPAddress.Any, port, listen =>
                    {
                        if (certificate is not null) listen.UseHttps(certificate);
                    });
                });
                web.ConfigureServices(services =>
                {
                    if (!package) return;
                    services.AddPageSpeedInverse(o =>
                    {
                        o.Sidecar.ListenPort = port;
                        o.Sidecar.OwnPublicPort = !ownListener;
                        o.ExcludePaths.Add("/skip/");
                        TestTimeouts.Apply(o.Sidecar);
                    });
                });
                web.Configure(app =>
                {
                    if (package && !forwardedHeadersFirst) app.UsePageSpeed();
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
                    if (package && forwardedHeadersFirst) app.UsePageSpeed();
                    app.Run(async context =>
                    {
                        var remote = context.Connection.RemoteIpAddress;
                        if (remote is { IsIPv4MappedToIPv6: true }) remote = remote.MapToIPv4();
                        var path = context.Request.Path.Value ?? "";
                        if ((path.EndsWith("/local-only", StringComparison.Ordinal)
                                && !(remote is not null && IPAddress.IsLoopback(remote)))
                            || (path.EndsWith("/office-only", StringComparison.Ordinal) && !Equals(remote, office)))
                        {
                            context.Response.StatusCode = StatusCodes.Status403Forbidden;
                            return;
                        }
                        var headers = context.Request.Headers;
                        context.Response.Headers[ViewHeader] =
                            $"remote={remote} scheme={context.Request.Scheme} https={context.Request.IsHttps} " +
                            $"host={context.Request.Host.Value} for=[{headers["X-Forwarded-For"]}] " +
                            $"proto=[{headers["X-Forwarded-Proto"]}] xhost=[{headers["X-Forwarded-Host"]}]";
                        context.Response.Headers[InternalSeenHeader] = string.Join(",", headers.Keys
                            .Where(k => k.StartsWith("X-PageSpeed-", StringComparison.OrdinalIgnoreCase)
                                && !k.Equals(InverseForwardTransformer.HopHeader, StringComparison.OrdinalIgnoreCase))
                            .OrderBy(k => k, StringComparer.OrdinalIgnoreCase));
                        context.Response.ContentType = "text/html";
                        await context.Response.WriteAsync(
                            "<!DOCTYPE html><html><head><title>view</title></head><body><p>view</p></body></html>");
                    });
                });
            });

        var host = builder.Build();
        await host.StartAsync();
        return host;
    }

    private sealed record ViewCase(string Name, (string Name, string Value)[] Headers, string Remote, string Scheme,
        string? Host = null);

    private static HttpClient NewViewClient() => new(new HttpClientHandler
    {
        UseProxy = false,
        AllowAutoRedirect = false,
        ServerCertificateCustomValidationCallback = (_, _, _, _) => true,
    });

    private static async Task<HttpResponseMessage> SendAsync(
        HttpClient client, string url, (string Name, string Value)[] headers)
    {
        using var request = new HttpRequestMessage(HttpMethod.Get, url);
        foreach (var (name, value) in headers)
        {
            request.Headers.TryAddWithoutValidation(name, value);
        }
        return await client.SendAsync(request);
    }

    private static string? Header(HttpResponseMessage response, string name) =>
        response.Headers.TryGetValues(name, out var values) ? string.Join(",", values) : null;

    /// <summary>
    /// Sends each case to the app without the package, to the excluded path and to
    /// the optimized path of the app with it, from this machine's own address of
    /// the given family, and compares the three views with each other and with the
    /// expected one. Also checks the two address rules for the last case.
    /// </summary>
    private async Task CompareViewsAsync(
        bool ipv6, bool forwardedHeaders, bool clientIsKnownProxy, bool tls, bool loopbackClient,
        Func<IPAddress, ViewCase[]> cases, IPAddress? office = null)
    {
        var address = loopbackClient ? (ipv6 ? IPAddress.IPv6Loopback : IPAddress.Loopback) : OwnAddress(ipv6);
        if (address is null || (ipv6 && !Socket.OSSupportsIPv6))
        {
            _output.WriteLine($"SKIP no IPv{(ipv6 ? 6 : 4)} address of this machine to send from");
            return;
        }
        var literal = ipv6 ? $"[{address}]" : address.ToString();
        var scheme = tls ? "https" : "http";
        using var certificate = tls ? NewCertificate() : null;
        var plainPort = EphemeralLoopbackPort.Allocate();
        var packagePort = EphemeralLoopbackPort.Allocate();
        var knownProxy = clientIsKnownProxy ? address : null;
        using var plain = await StartViewHostAsync(
            plainPort, false, ipv6, forwardedHeaders, knownProxy, office, certificate);
        using var withPackage = await StartViewHostAsync(
            packagePort, true, ipv6, forwardedHeaders, knownProxy, office, certificate);
        using var client = NewViewClient();
        var plainUrl = $"{scheme}://{literal}:{plainPort}";
        var packageUrl = $"{scheme}://{literal}:{packagePort}";

        // Every case is sent and written out before a difference fails the test.
        using var allCases = new FluentAssertions.Execution.AssertionScope();
        ViewCase? last = null;
        foreach (var c in cases(address))
        {
            last = c;
            using var absent = await SendAsync(client, plainUrl + "/view", c.Headers);
            using var bypassed = await SendAsync(client, packageUrl + "/skip/view", c.Headers);
            using var optimized = await SendAsync(client, packageUrl + "/view", c.Headers);
            var expected = $"remote={c.Remote} scheme={c.Scheme} https={c.Scheme == "https"} " +
                $"host={c.Host ?? literal + ":PORT"} ";
            var views = new[] { (absent, plainPort), (bypassed, packagePort), (optimized, packagePort) }
                .Select(v => (Header(v.Item1, ViewHeader) ?? $"status {(int)v.Item1.StatusCode}")
                    .Replace(":" + v.Item2, ":PORT"))
                .ToArray();
            _output.WriteLine($"{c.Name}\n  absent:    {views[0]}\n  bypassed:  {views[1]}\n  optimized: {views[2]}");

            optimized.Headers.Contains("X-Page-Speed").Should().BeTrue($"{c.Name}: the optimized path goes through nginx");
            bypassed.Headers.Contains("X-Page-Speed").Should().BeFalse($"{c.Name}: the excluded path does not");
            views[0].Should().StartWith(expected, $"{c.Name}: the app without the package");
            views[1].Should().Be(views[0], $"{c.Name}: a request that is not optimized looks as without the package");
            views[2].Should().Be(views[0], $"{c.Name}: an optimized request looks as without the package");
            Header(optimized, InternalSeenHeader).Should().BeEmpty($"{c.Name}: the app sees no internal header");
        }

        // The rules by address, with the headers of the last case.
        foreach (var rule in new[] { "/local-only", "/office-only" })
        {
            using var absent = await SendAsync(client, plainUrl + rule, last!.Headers);
            using var bypassed = await SendAsync(client, packageUrl + "/skip" + rule, last.Headers);
            using var optimized = await SendAsync(client, packageUrl + rule, last.Headers);
            _output.WriteLine($"{rule} ({last.Name}): absent {(int)absent.StatusCode}, " +
                $"bypassed {(int)bypassed.StatusCode}, optimized {(int)optimized.StatusCode}");
            var allowed = rule == "/local-only" ? loopbackClient : office is not null;
            absent.StatusCode.Should().Be(allowed ? HttpStatusCode.OK : HttpStatusCode.Forbidden, rule);
            bypassed.StatusCode.Should().Be(absent.StatusCode, $"{rule}: not optimized");
            optimized.StatusCode.Should().Be(absent.StatusCode, $"{rule}: optimized");
        }

        await withPackage.StopAsync();
        await plain.StopAsync();
    }

    private static readonly (string, string)[] NoHeaders = Array.Empty<(string, string)>();

    private static readonly (string, string)[] OwnForwardedHeaders =
    {
        ("X-Forwarded-For", "198.51.100.7"), ("X-Forwarded-Proto", "https"), ("X-Forwarded-Host", "other.example.test"),
    };

    private static readonly (string, string)[] OtherInternalHeaders =
    {
        ("X-PageSpeed-Peer", "198.51.100.7 4444 https"), ("X-PageSpeed-Peer", "127.0.0.1 4444 https"),
        ("X-PageSpeed-Forwarded-Proto", "https"), ("X-PageSpeed-Internal", "AAAAAAAAAAAAAAAAAAAAAA"),
        ("X-Forwarded-For", "127.0.0.1"),
    };

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_RequestView_DirectClient(bool ipv6)
    {
        if (SkipUnlessLiveNginx()) return;

        // The app trusts no proxy but loopback, so what a client sends in forwarded
        // headers changes nothing, and the client's own address is the visitor.
        await CompareViewsAsync(ipv6, forwardedHeaders: true, clientIsKnownProxy: false, tls: false,
            loopbackClient: false, cases: own => new[]
            {
                new ViewCase("plain request", NoHeaders, own.ToString(), "http"),
                new ViewCase("client sends forwarded headers", OwnForwardedHeaders, own.ToString(), "http"),
                new ViewCase("client sends internal headers", OtherInternalHeaders, own.ToString(), "http"),
            }, office: OwnAddress(ipv6));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_RequestView_BehindAFrontProxy(bool ipv6)
    {
        if (SkipUnlessLiveNginx()) return;

        // This machine's own address plays the front proxy: the app lists it as a
        // known proxy, and the requests carry what such a proxy adds.
        var visitor = ipv6 ? "2001:db8::9" : "203.0.113.9";
        await CompareViewsAsync(ipv6, forwardedHeaders: true, clientIsKnownProxy: true, tls: false,
            loopbackClient: false, cases: _ => new[]
            {
                new ViewCase("proxy headers", new[]
                {
                    ("X-Forwarded-For", visitor), ("X-Forwarded-Proto", "https"),
                    ("X-Forwarded-Host", "shop.example.test"),
                }, visitor, "https", "shop.example.test"),
                new ViewCase("visitor sent a forwarded address of its own", new[]
                {
                    ("X-Forwarded-For", "127.0.0.1, " + visitor), ("X-Forwarded-Proto", "https"),
                    ("X-Forwarded-Host", "shop.example.test"), ("X-PageSpeed-Peer", "127.0.0.1 4444 http"),
                }, visitor, "https", "shop.example.test"),
            }, office: IPAddress.Parse(visitor));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_RequestView_WithoutForwardedHeaderProcessing(bool ipv6)
    {
        if (SkipUnlessLiveNginx()) return;

        await CompareViewsAsync(ipv6, forwardedHeaders: false, clientIsKnownProxy: false, tls: false,
            loopbackClient: false, cases: own => new[]
            {
                new ViewCase("plain request", NoHeaders, own.ToString(), "http"),
                new ViewCase("client sends forwarded headers", OwnForwardedHeaders, own.ToString(), "http"),
            }, office: OwnAddress(ipv6));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_RequestView_Https(bool forwardedHeaders)
    {
        if (SkipUnlessLiveNginx()) return;

        // The app ends TLS itself: the scheme is https with or without the package.
        await CompareViewsAsync(ipv6: false, forwardedHeaders, clientIsKnownProxy: false, tls: true,
            loopbackClient: false, cases: own => new[]
            {
                new ViewCase("plain request", NoHeaders, own.ToString(), "https"),
                new ViewCase("client claims http", new[] { ("X-Forwarded-Proto", "http") }, own.ToString(), "https"),
            }, office: OwnAddress(false));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task S1_RequestView_LoopbackClient(bool ipv6)
    {
        if (SkipUnlessLiveNginx()) return;

        // A client on the machine itself is a loopback client in every case, and
        // loopback is a proxy the app trusts by default.
        await CompareViewsAsync(ipv6, forwardedHeaders: true, clientIsKnownProxy: false, tls: false,
            loopbackClient: true, cases: own => new[]
            {
                new ViewCase("plain request", NoHeaders, own.ToString(), "http"),
            });
    }

    [Fact]
    public async Task S1_RequestView_LocalCallerIsSeenFromTheOptimizersAddress()
    {
        if (SkipUnlessLiveNginx()) return;

        // A process on the machine can reach the two loopback ports of the package
        // directly. Without the value only the package knows, the app sees it from
        // the address of the optimizer's own requests.
        var port = EphemeralLoopbackPort.Allocate();
        using var host = await StartViewHostAsync(port, true, false, false, null, null, null);
        var endpoint = host.Services.GetRequiredService<InternalSidecarEndpoint>();
        using var client = NewViewClient();

        foreach (var target in new[] { endpoint.RawOriginLoopbackPort, endpoint.NginxLoopbackPort })
        {
            using var response = await SendAsync(client, $"http://127.0.0.1:{target}/view", OtherInternalHeaders);
            var view = Header(response, ViewHeader);
            _output.WriteLine($"port {target}: {view}");
            view.Should().StartWith("remote=224.0.0.0 scheme=http ");
            Header(response, InternalSeenHeader).Should().BeEmpty();
        }

        await host.StopAsync();
    }

    [Fact]
    public async Task S1_RequestView_ForwardedHeadersBeforeUsePageSpeed_IsRefused()
    {
        if (SkipUnlessLiveNginx()) return;
        var own = OwnAddress(false);
        if (own is null)
        {
            _output.WriteLine("SKIP no IPv4 address of this machine to send from");
            return;
        }

        // The order the README warns against. An optimized request is refused: the
        // app would see another scheme and host name than without the package.
        var port = EphemeralLoopbackPort.Allocate();
        using var host = await StartViewHostAsync(port, true, false, true, null, null, null, forwardedHeadersFirst: true);
        using var client = NewViewClient();
        using var scope = new FluentAssertions.Execution.AssertionScope();
        foreach (var headers in new[]
        {
            NoHeaders,
            new[] { ("X-Forwarded-Host", "other.example.test") },
            new[] { ("X-Forwarded-Proto", "https") },
            new[] { ("X-Forwarded-For", "127.0.0.1") },
            OwnForwardedHeaders,
        })
        {
            using var optimized = await SendAsync(client, $"http://{own}:{port}/view", headers);
            using var bypassed = await SendAsync(client, $"http://{own}:{port}/skip/view", headers);
            var sent = string.Join(", ", headers.Select(h => h.Item1));
            _output.WriteLine($"sent [{sent}]: optimized {(int)optimized.StatusCode} {Header(optimized, ViewHeader)}\n" +
                $"  not optimized {(int)bypassed.StatusCode} {Header(bypassed, ViewHeader)}");
            // The app refuses the second leg and closes it; the visitor gets nginx's 502.
            optimized.StatusCode.Should().Be(HttpStatusCode.BadGateway, $"sent [{sent}]");
            Header(optimized, ViewHeader).Should().BeNull($"sent [{sent}]: the request does not reach the app's own code");
            (Header(bypassed, ViewHeader) ?? "").Should().StartWith($"remote={own} scheme=http https=False host={own}:{port} ");
        }

        await host.StopAsync();
    }
}
