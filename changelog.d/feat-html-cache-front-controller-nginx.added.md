- **nginx: pages behind a front controller are stored and served by the HTML
  cache.** WordPress, Drupal and Laravel pretty URLs reach `index.php` through
  an internal redirect (`try_files $uri $uri/ /index.php?$args;`, or the
  `index` directive for a directory URL). With a C API 1.15 optimizer
  library such a page is now stored and served under the client's URL, for
  both the HTML page and its Markdown copy. What an operator can rely on:
  - The page is bound to the URI the redirect sends the request to (with its
    arguments): a rule that sends some visitors elsewhere (a `map` into the
    `try_files` fallback, for example) never hands them another target's
    page. A rule that changes the answer without changing that URI, such as
    a `fastcgi_param` set from a `map`, is not covered and stays with the
    pages that personalise without `Vary`.
  - The cached answer is given in the target's location, after its access
    phase: `allow`/`deny`, `auth_basic` and `auth_request` there apply to a
    stored page as they do to the origin's.
  - Only one redirect from the client URL qualifies, and only one that the
    module saw start from the client's own request. `error_page` (except
    `error_page 404 = /index.php` with `recursive_error_pages on`, which nginx
    makes indistinguishable from `try_files`), `X-Accel-Redirect`, named
    locations, a `rewrite` ahead of the redirect and a second redirect are
    never stored or served, and are counted in `daemon_html_internal_refused`
    with the cause in the decision log.
  - Every check reads the client's own method: a `POST` that `error_page`
    sends on as a `GET` is never answered from the cache, and invalidates the
    stored page of its URL once.
  - With an older library nothing internally redirected is stored or served;
    pages nginx answers without a redirect are unchanged.
- **nginx: nothing is stored in the HTML cache before nginx 1.13.10**, where
  nothing is served from it either, so an upgrade never serves a page stored
  there. The warning about this is logged only when the HTML cache serves.
