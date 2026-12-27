// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

using System.Net;
using System.Net.Sockets;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

/// <summary>
/// Ports for the web servers of the live tests. A test picks its port before the
/// host starts, and the host then picks ports of its own for the sidecar by asking
/// the system for a free one. A port that the system gave out and the test let go
/// again can be given out a second time, to the sidecar, before the web server
/// binds it. So these ports come from a range below the ones the system gives out
/// for port 0 on Linux, macOS and Windows with their default settings.
/// </summary>
internal static class TestPorts
{
    internal const int First = 20000;
    internal const int Last = 29999;

    private static readonly TestPortRange Shared = new(First, Last);

    /// <summary>
    /// Returns a port that no test of this process got before and that was free on
    /// all addresses when it was tried.
    /// </summary>
    internal static int Allocate() => Shared.Allocate();
}

/// <summary>Gives out the ports of one range, each once, starting anywhere in it.</summary>
internal sealed class TestPortRange
{
    private readonly object _gate = new();
    private readonly int _first;
    private readonly int _last;
    private int _next;

    internal TestPortRange(int first, int last)
    {
        _first = first;
        _last = last;
        _next = first + Random.Shared.Next(last - first + 1);
    }

    /// <summary>The port after <paramref name="port"/> in this range.</summary>
    internal int After(int port) => port == _last ? _first : port + 1;

    /// <summary>
    /// Returns a port that this range did not give out before and that was free on
    /// all addresses when it was tried.
    /// </summary>
    internal int Allocate()
    {
        lock (_gate)
        {
            for (var tried = 0; tried <= _last - _first; tried++)
            {
                var port = _next;
                _next = After(port);
                if (IsFree(IPAddress.Any, port) &&
                    (!Socket.OSSupportsIPv6 || IsFree(IPAddress.IPv6Any, port)))
                {
                    return port;
                }
            }
        }
        throw new InvalidOperationException($"No free port between {_first} and {_last}.");
    }

    private static bool IsFree(IPAddress address, int port)
    {
        var listener = new TcpListener(address, port);
        try
        {
            listener.Start();
        }
        catch (SocketException)
        {
            return false;
        }
        listener.Stop();
        return true;
    }
}
