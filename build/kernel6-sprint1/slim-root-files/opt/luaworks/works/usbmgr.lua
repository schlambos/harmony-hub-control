module((...), package.seeall)
local log = require("log").logger("w.usbmgr")

-- Melodious 3.0: the USB port belongs to melodious-usbd (HID gadget) and to
-- usb_port_service.sh (host role). Stock usbmgr killed usbhid, unloaded the
-- gadget modules and tried to load a 2.6 host stack the first time anything
-- required it. This stand-in keeps the API and does none of that: no shell
-- command, no hostname check. Moosehead (046d:c12e/c12f) detection is gone,
-- so getUSBDeviceInfo and getSerial return nil, which both callers handle.
MSG_USBMGR_MODE_CHANGED = "w.usbmgr_mode_changed"

local function noop(name)
  log.debug(name .. ": not supported on 3.0, ignored")
end

function loadUSBDevice() noop("loadUSBDevice") end
function loadUSBNetDevice() noop("loadUSBNetDevice") end
function loadUSBHost() noop("loadUSBHost") end
function autoUSBSwap() noop("autoUSBSwap") end

function getUSBMode() return "usbhid" end
function isUSBActive() return true end
function getUSBDeviceInfo() return nil end
function getSerial() return nil end
