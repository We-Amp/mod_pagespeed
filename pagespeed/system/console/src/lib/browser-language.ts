// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Some browsers report a language that is not a valid language tag:
 * Chromium in a container without a language set says "en-US@posix". The
 * chart library passes `navigator.language` to Intl while its code loads,
 * which then throws and takes the whole console with it. The console's own
 * numbers and dates always name "en-US", so that is the language such a
 * browser gets here. main.ts imports this module first, before any other
 * code runs.
 */
export const FALLBACK_LANGUAGE = "en-US";

/** Whether Intl takes `language` as a language tag. */
export function isLanguageTag(language: unknown): boolean {
  if (typeof language !== "string") return false;
  try {
    return Intl.getCanonicalLocales(language).length === 1;
  } catch {
    return false;
  }
}

/** Gives `nav` a language Intl accepts, when its own is not one. */
export function repairLanguage(nav: { readonly language?: unknown }): void {
  if (isLanguageTag(nav.language)) return;
  Object.defineProperty(nav, "language", { value: FALLBACK_LANGUAGE, configurable: true });
}

if (typeof navigator !== "undefined") repairLanguage(navigator);
