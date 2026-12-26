// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

using System.Text.RegularExpressions;
using FluentAssertions;
using WeAmp.PageSpeed.AspNetCore.DependencyInjection;
using Xunit;

namespace WeAmp.PageSpeed.AspNetCore.Tests;

/// <summary>
/// The README's examples are pasted into a new Program.cs, where the project
/// template imports no namespace of this package.
/// </summary>
public class ReadmeExampleTests
{
    [Fact]
    public void ExamplesThatAddTheMiddlewareNameItsNamespace()
    {
        var readme = File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "PackageReadme.md"));
        var examples = Regex.Matches(readme, "```csharp\r?\n(.*?)```", RegexOptions.Singleline)
            .Select(m => m.Groups[1].Value)
            .Where(code => code.Contains("app.UsePageSpeed()"))
            .ToList();

        examples.Should().HaveCountGreaterThanOrEqualTo(2);
        typeof(PageSpeedApplicationBuilderExtensions).Namespace
            .Should().Be(typeof(PageSpeedServiceCollectionExtensions).Namespace);
        examples.Should().OnlyContain(code =>
            code.Contains($"using {typeof(PageSpeedServiceCollectionExtensions).Namespace};"));
    }
}
