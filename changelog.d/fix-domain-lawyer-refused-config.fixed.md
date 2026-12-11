- **A refused domain mapping no longer leaves part of itself behind.**
  Before, parts of a refused mapping could stay in effect. Source domains of
  the same directive that were accepted stay mapped, as before.
- **Wildcarded source domains of `MapRewriteDomain` and `MapOriginDomain`
  keep the whole path.** A URL matched by a source such as `*.example.com:*`,
  `http*://example.com` or `[*]` is now mapped to the target with its path
  intact; before, it could come out with a doubled slash
  (`http://localhost//a.css`).
