- **ASP.NET Core package: WebSocket connections work with the documented
  setup.** With `UsePageSpeed()` first in the pipeline, a WebSocket handshake
  failed unless the app also called `UseWebSockets()` before it, so SignalR and
  Blazor Server could not use their WebSocket transport and a plain WebSocket
  endpoint answered with an error. WebSocket requests now go straight to the app.
