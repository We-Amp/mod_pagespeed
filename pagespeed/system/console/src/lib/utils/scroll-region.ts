// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * A frame that scrolls sideways is a named region and a tab stop, so a
 * keyboard can scroll it; a frame whose content fits is neither, so it adds
 * no stop and no landmark that does nothing. Checked again whenever the frame
 * or its content changes size.
 */
export function scrollRegion(node: HTMLElement, label: string) {
  let name = label;
  const update = () => {
    if (node.scrollWidth > node.clientWidth + 1) {
      node.setAttribute("role", "region");
      node.setAttribute("tabindex", "0");
      node.setAttribute("aria-label", name);
    } else {
      node.removeAttribute("role");
      node.removeAttribute("tabindex");
      node.removeAttribute("aria-label");
    }
  };
  const observer = typeof ResizeObserver === "function" ? new ResizeObserver(update) : null;
  const watch = () => {
    observer?.disconnect();
    observer?.observe(node);
    if (node.firstElementChild) observer?.observe(node.firstElementChild);
  };
  watch();
  update();
  return {
    update(next: string) {
      name = next;
      watch();
      update();
    },
    destroy() {
      observer?.disconnect();
    },
  };
}
