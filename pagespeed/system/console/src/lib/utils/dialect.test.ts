// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { beforeEach, describe, expect, it } from "vitest";
import {
  DIALECT_STORAGE_KEY,
  chooseDialect,
  neutralSnippet,
  noteServerType,
  onDialectChoice,
  pickDialect,
  reportedServerType,
  resetDialectForTesting,
  serverTypeOf,
} from "./dialect";

function memoryStorage(initial: Record<string, string> = {}): Storage {
  const map = new Map(Object.entries(initial));
  return {
    getItem: (k: string) => map.get(k) ?? null,
    setItem: (k: string, v: string) => void map.set(k, v),
    removeItem: (k: string) => void map.delete(k),
    clear: () => map.clear(),
    key: () => null,
    get length() {
      return map.size;
    },
  };
}

const refusing = {
  getItem: () => {
    throw new Error("blocked");
  },
  setItem: () => {
    throw new Error("blocked");
  },
} as unknown as Storage;

beforeEach(() => resetDialectForTesting());

describe("the web server the module reports", () => {
  it("reads the four servers /config names, and nothing else", () => {
    expect(serverTypeOf("apache")).toBe("apache");
    expect(serverTypeOf("nginx")).toBe("nginx");
    expect(serverTypeOf("iis")).toBe("iis");
    expect(serverTypeOf("envoy")).toBe("envoy");
    expect(serverTypeOf("")).toBeNull();
    expect(serverTypeOf(undefined)).toBeNull();
    expect(serverTypeOf("Apache")).toBeNull();
    expect(serverTypeOf("toString")).toBeNull();
    expect(serverTypeOf(3)).toBeNull();
  });

  it("an answer that does not say keeps what an earlier one said, and a change is told to every listener", () => {
    let told = 0;
    const off = onDialectChoice(() => told++);
    noteServerType(undefined);
    expect(reportedServerType()).toBeNull();
    expect(told).toBe(0);
    noteServerType("apache");
    noteServerType("apache");
    noteServerType("");
    expect(reportedServerType()).toBe("apache");
    expect(told).toBe(1);
    off();
  });
});

describe("the syntax-neutral form of a snippet", () => {
  it("is the option and its value, one per line, when every line is a plain option", () => {
    expect(neutralSnippet({ apache: "ModPagespeedImageMaxRewritesAtOnce 16", nginx: "pagespeed ImageMaxRewritesAtOnce 16;" })).toBe(
      "ImageMaxRewritesAtOnce 16",
    );
    expect(neutralSnippet({ nginx: 'pagespeed DisableFilters {filter};\npagespeed Disallow "/a";' })).toBe(
      'DisableFilters {filter}\nDisallow "/a"',
    );
  });

  it("none for a server's own directives, or without an nginx form", () => {
    expect(neutralSnippet({ nginx: "location /pagespeed_admin {\n  allow 127.0.0.1;\n}" })).toBeNull();
    expect(neutralSnippet({ apache: "ModPagespeedEnableCachePurge on" })).toBeNull();
  });
});

describe("the preselected snippet tab", () => {
  const ALL = ["apache", "nginx", "iis"] as const;
  const remembered = (d: string) => memoryStorage({ [DIALECT_STORAGE_KEY]: d });

  it("nothing chosen, reported or remembered: no tab", () => {
    expect(pickDialect(ALL, memoryStorage())).toBeUndefined();
    expect(pickDialect(["nginx", "iis"], memoryStorage())).toBeUndefined();
    expect(pickDialect([], memoryStorage())).toBeUndefined();
  });

  it("the remembered tab, when the server does not say", () => {
    expect(pickDialect(ALL, remembered("iis"))).toBe("iis");
  });

  it("a stored value outside the vocabulary is ignored", () => {
    expect(pickDialect(ALL, remembered("<script>"))).toBeUndefined();
    expect(pickDialect(ALL, remembered("envoy"))).toBeUndefined();
  });

  it("the reported server comes before the remembered tab", () => {
    noteServerType("nginx");
    expect(pickDialect(ALL, remembered("iis"))).toBe("nginx");
  });

  it("Envoy has no tab: the remembered one, else none", () => {
    noteServerType("envoy");
    expect(pickDialect(ALL, remembered("iis"))).toBe("iis");
    expect(pickDialect(ALL, memoryStorage())).toBeUndefined();
  });

  it("each only when the snippet offers it: a reported server it lacks yields to the remembered one", () => {
    noteServerType("iis");
    expect(pickDialect(["apache", "nginx"], remembered("nginx"))).toBe("nginx");
    expect(pickDialect(["apache", "nginx"], memoryStorage())).toBeUndefined();
    // A chosen server it lacks yields to the reported one, then to the remembered one.
    const storage = memoryStorage();
    chooseDialect("iis", storage);
    noteServerType("nginx");
    expect(pickDialect(["apache", "nginx"], storage)).toBe("nginx");
    expect(pickDialect(ALL, storage)).toBe("iis");
  });

  it("a tab chosen in this page view comes first, is remembered, and is told to every listener", () => {
    const storage = memoryStorage();
    noteServerType("nginx");
    let told = 0;
    const off = onDialectChoice(() => told++);
    chooseDialect("apache", storage);
    expect(pickDialect(ALL, storage)).toBe("apache");
    expect(storage.getItem(DIALECT_STORAGE_KEY)).toBe("apache");
    expect(told).toBe(1);
    off();
    chooseDialect("iis", storage);
    expect(told).toBe(1);
  });

  it("storage that refuses costs only the memory across visits", () => {
    expect(pickDialect(ALL, refusing)).toBeUndefined();
    chooseDialect("iis", refusing);
    expect(pickDialect(ALL, refusing)).toBe("iis");
  });
});
