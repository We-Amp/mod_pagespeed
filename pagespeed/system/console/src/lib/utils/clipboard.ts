// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Copies text to the clipboard. The browser refuses the clipboard API on a
 * console opened over plain HTTP; then the text is copied through a hidden,
 * selected text area, and the focus goes back where it was. Resolves to
 * whether the text was copied.
 */
export async function copyToClipboard(text: string): Promise<boolean> {
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    // Not allowed here: the fallback below.
  }
  const area = document.createElement("textarea");
  area.value = text;
  area.setAttribute("readonly", "");
  area.className = "visually-hidden";
  const focused = document.activeElement instanceof HTMLElement ? document.activeElement : null;
  document.body.append(area);
  area.select();
  let copied = false;
  try {
    copied = document.execCommand("copy");
  } catch {
    // Not copied: the caller says so.
  }
  area.remove();
  focused?.focus();
  return copied;
}

/** The status line after a Copy. */
export function copyStatus(copied: boolean): string {
  return copied ? "Copied" : "Not copied: select the text and copy it";
}
