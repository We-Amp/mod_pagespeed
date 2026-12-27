// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

using System.Net;
using System.Net.Sockets;
using FluentAssertions;
using WeAmp.PageSpeed.AspNetCore.Internal;
using Xunit;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

public class TestPortsTests
{
    [Fact]
    public void ThePortsTheSidecarGetsAreNotInTheRangeOfTheTests()
    {
        // What the host does for the sidecar's ports, many times over.
        for (var i = 0; i < 2000; i++)
        {
            EphemeralLoopbackPort.Allocate().Should().NotBeInRange(TestPorts.First, TestPorts.Last,
                "the ports this machine gives out for port 0 must not overlap the ports of the tests, " +
                $"{TestPorts.First} to {TestPorts.Last}: its system port range is set to include them");
        }
    }

    [Fact]
    public void NoPortIsGivenTwice_AndAPortInUseIsLeftOut()
    {
        // A range of this test alone: the other tests take their ports from
        // TestPorts while this one runs. It is below the system's ports too.
        const int first = 30000;
        const int last = 30999;
        var range = new TestPortRange(first, last);
        var seen = new HashSet<int>();

        // Hold the port that would come next. Something else on the machine can
        // have it by now; then go on from there.
        TcpListener? holder = null;
        var held = 0;
        for (var attempt = 0; attempt < 100 && holder is null; attempt++)
        {
            var port = range.Allocate();
            port.Should().BeInRange(first, last);
            seen.Add(port).Should().BeTrue($"port {port} was given before");
            held = range.After(port);
            var listener = new TcpListener(IPAddress.Any, held);
            try
            {
                listener.Start();
                holder = listener;
            }
            catch (SocketException)
            {
            }
        }
        holder.Should().NotBeNull("one of 100 ports in a row can be bound");

        try
        {
            for (var i = 0; i < 50; i++)
            {
                var port = range.Allocate();
                port.Should().NotBe(held);
                seen.Add(port).Should().BeTrue($"port {port} was given before");
            }
        }
        finally
        {
            holder!.Stop();
        }
    }
}
