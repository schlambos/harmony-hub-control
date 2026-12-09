/* The page's single gateway connection. Imported by the transport
   (js/api.js), the shared state (js/state.js), the hold transport
   (js/views/key-repeat.js) and the shell (js/app.js), so every view uses
   the same socket. The shell starts it. */

import { createGatewayClient } from "./client.js";

export const gateway = createGatewayClient();
