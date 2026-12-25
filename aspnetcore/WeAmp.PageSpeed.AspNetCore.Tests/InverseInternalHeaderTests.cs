// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

using FluentAssertions;
using Microsoft.AspNetCore.Http;
using WeAmp.PageSpeed.AspNetCore.Internal;
using Xunit;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

/// <summary>
/// Tier 1: the internal headers of the Inverse forward when a request already
/// carries them, on the public port and on the raw-origin port.
/// </summary>
public class InverseInternalHeaderTests
{
    private const string Dest = "http://127.0.0.1:5100";

    private static async Task<HttpRequestMessage> Transform(
        InternalSidecarEndpoint endpoint, string scheme, string remoteIp = "203.0.113.9",
        IDictionary<string, string>? headers = null)
    {
        var ctx = InverseTestSupport.NewContext(
            scheme: scheme, host: "shop.example.com", path: "/index.html", remoteIp: remoteIp, headers: headers);
        var proxyReq = new HttpRequestMessage(HttpMethod.Get, Dest + "/index.html");
        await new InverseForwardTransformer(endpoint).TransformRequestAsync(ctx, proxyReq, Dest, CancellationToken.None);
        return proxyReq;
    }

    private static int Count(HttpRequestMessage req, string name) =>
        req.Headers.TryGetValues(name, out var v) ? v.Count() : 0;

    private static async Task<DefaultHttpContext> RawOriginRequest(
        InternalSidecarEndpoint ep, string? nonce, params (string Name, string Value)[] headers)
    {
        var mw = InverseTestSupport.NewMiddleware(new StubPageSpeedForwarder(), ep);
        var ctx = InverseTestSupport.NewContext(rawOrigin: true, scheme: "http");
        if (nonce is not null) ctx.Request.Headers[InverseForwardTransformer.InternalHeader] = nonce;
        foreach (var (name, value) in headers) ctx.Request.Headers.Append(name, value);
        await mw.InvokeAsync(ctx);
        InverseTestSupport.NextWasCalled(ctx).Should().BeTrue();
        ctx.Request.Headers.ContainsKey(InverseForwardTransformer.PeerHeader).Should().BeFalse();
        ctx.Request.Headers.ContainsKey(InverseForwardTransformer.ReceivedProtoHeader).Should().BeFalse();
        ctx.Request.Headers.ContainsKey(InverseForwardTransformer.InternalHeader).Should().BeFalse();
        return ctx;
    }

    [Theory]
    [InlineData("203.0.113.9", "https", "203.0.113.9 0 https")]
    [InlineData("2001:db8::9", "http", "2001:db8::9 0 http")]
    [InlineData("", "http", "- 0 http")]
    public async Task ForwardedRequest_RecordsPeerAndScheme_ReplacingWhatTheClientSent(
        string remoteIp, string scheme, string expected)
    {
        var req = await Transform(InverseTestSupport.NewEndpoint(), scheme: scheme, remoteIp: remoteIp,
            headers: new Dictionary<string, string> { [InverseForwardTransformer.PeerHeader] = "127.0.0.1 1 https" });
        req.Headers.GetValues(InverseForwardTransformer.PeerHeader).Should().Equal(expected);
    }

    [Fact]
    public async Task ForwardedRequest_RecordsReceivedXForwardedProto_ReplacingWhatTheClientSent()
    {
        var none = await Transform(InverseTestSupport.NewEndpoint(), scheme: "http",
            headers: new Dictionary<string, string> { [InverseForwardTransformer.ReceivedProtoHeader] = "https" });
        Count(none, InverseForwardTransformer.ReceivedProtoHeader).Should().Be(0);

        var sent = await Transform(InverseTestSupport.NewEndpoint(), scheme: "http",
            headers: new Dictionary<string, string>
            {
                [InverseForwardTransformer.ForwardedProtoHeader] = "https",
                [InverseForwardTransformer.ReceivedProtoHeader] = "http",
            });
        sent.Headers.GetValues(InverseForwardTransformer.ReceivedProtoHeader).Should().Equal("https");
    }

    [Theory]
    [InlineData(null, "203.0.113.9 51234 https")]            // no nonce
    [InlineData("AAAAAAAAAAAAAAAAAAAAAA", "203.0.113.9 51234 https")] // another nonce
    [InlineData("", "203.0.113.9 51234 https")]
    [InlineData("valid", "not-an-address 51234 https")]
    [InlineData("valid", "203.0.113.9 -1 https")]
    [InlineData("valid", "203.0.113.9 51234")]
    public async Task RawOrigin_KeepsTheLoopbackPeer_WithoutAValidInternalValue(string? nonce, string peer)
    {
        var ep = InverseTestSupport.NewEndpoint();
        if (nonce == "valid") nonce = InverseForwardTransformer.EncodeNonce(ep.InternalNonce);
        var ctx = await RawOriginRequest(ep, nonce,
            (InverseForwardTransformer.PeerHeader, peer),
            (InverseForwardTransformer.ReceivedProtoHeader, "https"));

        ctx.Connection.RemoteIpAddress.Should().Be(PageSpeedInverseMiddleware.OwnFetchAddress);
        ctx.Connection.RemotePort.Should().Be(0);
        ctx.Request.Scheme.Should().Be("http");
        ctx.Request.Headers.ContainsKey(InverseForwardTransformer.ForwardedProtoHeader).Should().BeFalse();
    }

    [Fact]
    public async Task RawOrigin_KeepsTheLoopbackPeer_WhenThePeerHeaderIsRepeated()
    {
        var ep = InverseTestSupport.NewEndpoint();
        var ctx = await RawOriginRequest(ep, InverseForwardTransformer.EncodeNonce(ep.InternalNonce),
            (InverseForwardTransformer.PeerHeader, "203.0.113.9 51234 https"),
            (InverseForwardTransformer.PeerHeader, "198.51.100.7 51234 https"));

        ctx.Connection.RemoteIpAddress.Should().Be(PageSpeedInverseMiddleware.OwnFetchAddress);
        ctx.Connection.RemotePort.Should().Be(0);
    }

    [Fact]
    public async Task PublicPort_DoesNotReadTheInternalPeerHeader()
    {
        // Not optimized (a POST): the request goes on as it is, with its own peer.
        var ep = InverseTestSupport.NewEndpoint();
        var mw = InverseTestSupport.NewMiddleware(new StubPageSpeedForwarder(), ep);
        var ctx = InverseTestSupport.NewContext(method: "POST", remoteIp: "203.0.113.9", scheme: "http",
            headers: new Dictionary<string, string>
            {
                [InverseForwardTransformer.PeerHeader] = "127.0.0.1 1 https",
                [InverseForwardTransformer.InternalHeader] = InverseForwardTransformer.EncodeNonce(ep.InternalNonce),
            });

        await mw.InvokeAsync(ctx);

        InverseTestSupport.NextWasCalled(ctx).Should().BeTrue();
        ctx.Connection.RemoteIpAddress!.ToString().Should().Be("203.0.113.9");
        ctx.Request.Scheme.Should().Be("http");
    }

    [Fact]
    public async Task RawOrigin_OwnRequestOfTheOptimizer_IsNotALocalRequest()
    {
        // No internal value at all: a request the optimizer makes itself.
        var ctx = await RawOriginRequest(InverseTestSupport.NewEndpoint(), null);

        ctx.Connection.RemoteIpAddress!.ToString().Should().Be("224.0.0.0");
        ctx.Connection.RemotePort.Should().Be(0);
    }
}
