-- A response answered with the directory's ErrorDocument, from a handler
-- that goes on writing after that.
function handle(r)
  r.content_type = "application/javascript"
  r.headers_out["X-Refused"] = "control\1character"
  for i = 1, 4000 do
    r:puts("var line" .. i .. " = \"text " .. i .. "\";\n")
  end
  return apache2.OK
end
