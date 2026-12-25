- **ASP.NET Core package: redirects keep the port of the request.** With the app
  on a port other than 80 or 443, for example 8080 or a mapped container port,
  the app received the Host header of an optimized request without its port. A
  redirect the app built from it, such as the one to the login page, pointed at
  the default port. The app now receives the Host header as the browser sent it.
