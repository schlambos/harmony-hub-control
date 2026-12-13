# HTTP devices

Use an HTTP device for a plug, light or other appliance with a local HTTP API.
The Harmony Hub sends requests itself. You can close the browser after setup.
No Home Assistant, broker or cloud connection is required.

## Add a subwoofer plug

1. Give the plug a stable private IPv4 address, for example with a DHCP reservation.
2. Open the hub's web app and choose **Devices → + → HTTP Device**.
3. Name the device **Subwoofer**. Leave both methods on **GET** and enter the
   two URLs below, replacing the example IP with the address of your plug.
4. Choose **Test PowerOn**, then **Test PowerOff**. These buttons operate the
   real device immediately, even before saving. Check the plug as well as the
   HTTP status. Testing bypasses Harmony's power tracking, so leave the plug
   in its original state.
5. Choose **Save device**. To change a URL later, choose **Edit details** on
   the existing device. Keeping the device and command names stable preserves
   the references used by activities and buttons.

| Device | PowerOn | PowerOff |
| --- | --- | --- |
| Shelly Gen2 or later, switch 0 | `http://192.168.1.100/rpc/Switch.Set?id=0&on=true` | `http://192.168.1.100/rpc/Switch.Set?id=0&on=false` |
| Tasmota, first relay | `http://192.168.1.102/cm?cmnd=Power%20On` | `http://192.168.1.102/cm?cmnd=Power%20Off` |

These examples assume local control without authentication. Use the correct
relay for your hardware. Avoid a toggle for either power command, since
repeating it would reverse the intended state.

After saving, open the device’s **Remote** tab. **Power On** and **Power Off**
send the saved commands directly, without starting or ending an activity.

## Include the plug in activities

In **Activities**, edit each activity that needs the subwoofer. Under
**Devices → Add another job → Also turn on with this activity**, select
**Subwoofer**. Keep the receiver assigned to **Sound / volume**. Review
the power order and save. The plug needs no input or extra start/end steps.

Try **Watch TV → Listen to music → Turn off** with the same plug in both
activities. Under normal power settings the first activity turns on the
plug, the switch leaves it on, and **Turn off** turns it off. Switching to
an activity without the plug normally turns it off too. The usual
[power settings](ACTIVITIES_GUIDE.md#how-activities-work) still apply.

Melodious blocks deletion while an activity uses the device. To delete
the plug, first remove it from each activity that uses it and save each
activity. Then return to **Devices** to delete the plug.

## POST and extra commands

Choose **Add command** to expose another named command for a button or
sequence. Each command has its own method and URL. For a device expecting
JSON, choose **POST**, open **Headers and request body**, enter
`application/json` for **Content-Type**, and put the literal text the
device expects in **POST body**, for example `{"power":true}`.

Only **Content-Type** and **Accept** are supported. Bodies are optional on
POST and unavailable on GET. Encode spaces in URLs as `%20`. The hub allows
16 HTTP devices, 32 commands per device, 1,024 bytes per URL, 1,024 bytes
of additional headers, 2,048 bytes per body and 64 KiB for the whole set.

## Failures and privacy

- Use an address in `10.0.0.0/8`, `172.16.0.0/12` or `192.168.0.0/16`.
  An explicit port is optional. The hub does not follow redirects, resolve
  hostnames, use HTTPS or send requests to its own interface addresses.
- Use only on a trusted LAN. Enable **Settings → System → Sign-in**.
  Anyone with web app access can view and test endpoints. HTTP is unencrypted.
  Keep credentials out of URLs and bodies. Owner backups include the full
  configuration even when sign-in is off. Treat backups as private.
- The hub accepts an activity command before the plug responds, so a slow
  plug does not hold up the Harmony IP queue. Commands for the same device
  run in order, with room for four waiting commands. Excess commands are
  dropped and logged. Acknowledgement does not guarantee physical operation.
- Connection setup gets one second within a two-second total deadline per
  outbound request. Only HTTP 2xx counts as success. The hub ignores response
  bodies, does not retry and does not poll for state. A device may report
  an application error inside a successful HTTP response.
- If the plug was offline at startup, switching to another activity that
  shares it may leave it off. Once it is reachable, use **Remote → Power On**
  to bring it back in sync. A timeout alone does not tell you whether the
  plug switched, so check its state first.
- If Harmony and the plug disagree, check the address and relay with **Test**,
  then send the appropriate discrete command to restore the expected state.
  The web server logs device and command identifiers and the outcome without
  request URLs, bodies or header values.

## Test a slow plug with a real Hub

From the repository root on a Mac, run the following on a trusted LAN.
Replace the example with the Mac's LAN address. The mock has no authentication,
keeps its state in memory and never controls a real relay.

```sh
python3 tools/http-devices-test/mock_plug.py --bind 192.168.1.25 --delay-on 10
```

Copy the printed PowerOn and PowerOff URLs into a new HTTP device as GET
commands. Use **Test PowerOn**. The mock switches on immediately and holds
the response for ten seconds. Expect a timeout in the editor and a client
disconnect in the terminal after about two seconds. The printed status URL
should still report `"output": true`. Use **Test PowerOff** to reset it.

Save the device and give it the power-only job in a test activity. Start
the activity with the physical remote. Check that other devices still
respond while the mock delays its reply. End the activity. If PowerOff
arrives at the Hub during the wait, it should run as soon as PowerOn times
out. The mock should finish off. Check the log for a single PowerOn and
a single PowerOff. The editor's Test buttons bypass the activity queue.

A timeout ends one request. Further commands still run, including another
PowerOn. Restart the mock without `--delay-on 10` to check normal operation,
or use `--delay-off 10` to test a slow shutdown. Press Ctrl+C to stop.

## Hardware test results

On 13 December 2026, a Harmony Hub running a development build of Melodious
2.6.0-rc2.1 sent GET commands to the local mock plug. Testing included the
physical Harmony remote. **Watch DVD** and **Play Nintendo** included the
subwoofer. **Watch Apple TV** did not. The mock recorded the requests and
timings. These tests did not exercise a physical relay.

| Test | Observed result |
| --- | --- |
| Immediate and one-second replies | Both power commands succeeded at each delay. |
| Subwoofer-only activity | Starting sent `PowerOn` and ending sent `PowerOff`. Both returned HTTP 200. |
| Watch DVD → Play Nintendo → Power Off | The mock received one `PowerOn` at startup and one `PowerOff` at shutdown. Switching activities sent no request. |
| Watch DVD → Play Nintendo → Watch DVD → Power Off with both replies delayed ten seconds | The hub closed the connections after 2.004 s for `PowerOn` and 2.009 s for `PowerOff`. Neither switch sent another request. The remote stayed responsive throughout. |
| Start Watch DVD with the mock stopped, start the mock, switch to Play Nintendo, then power off | Switching sent no `PowerOn` retry. The mock received `PowerOff` at shutdown without a hub restart. |

After a hub reboot, **Watch Apple TV** still appeared active. The following
sequence verified that the saved commands and activity assignments still
worked without reconfiguration.

| Action after reboot | Request received by the mock |
| --- | --- |
| Start Watch DVD | `PowerOn` |
| Switch to Watch Apple TV | `PowerOff` |
| Switch to Watch DVD | `PowerOn` |
| Switch to Play Nintendo | None |
| Power off | `PowerOff` |

Melodious blocked an attempt to delete the subwoofer while activities
still used it. After the subwoofer was removed from those activities,
they continued to work and the mock logged no further requests.
