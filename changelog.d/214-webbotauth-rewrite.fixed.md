- nginx: a request with a Web Bot Auth signature is now also counted, and
  recognized by `WebBotAuthBotDetection`, when a `rewrite` rule changed its
  URL. Before, only `$x_verified_bot` showed its verdict. A request that nginx
  refuses early and answers with an `error_page` of its own is now counted too.
  Each client request still counts once, whatever internal redirects follow.
