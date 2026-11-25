# RDP architecture status

## Existing implementation

`base/services/rdpserver/` is an optional x86-64 user-mode application built separately against FreeRDP and OpenSSL. Its registry INF starts it with the interactive desktop via the user's `Run` key. `PostConnect` checks credentials from the INI, then uses GDI capture and `SendInput` on the existing console. NLA is disabled. The in-tree `rdpserver.ini` has `enabled=0`. The executable is staged when `RDPSERVER_DIR` points to an external build.

The existing component is intended for a controlled test LAN. The native server requires an interactive logon lifecycle, session isolation and explicit activation during setup.

## Required design work

SMSS already calls `SystemSessionCreate` while starting the system and console sessions. A remote session still needs a supported way to start its subsystem processes and Winlogon, plus a lifecycle owner for disconnect, reconnect and teardown. The current `WTSConnectSessionW` and `WTSDisconnectSession` are stubs that return success. The connect stub also formats its password argument into the debug trace. Real credentials must use a logon path that keeps them out of diagnostics.

A first service should authenticate local accounts through the operating system, apply remote logon access policy, and bind each accepted connection to the resulting session before allowing desktop capture or input. Confirm the existing LSA logon path and session setup against Windows 11 before using them. Keep activation explicit in Setup and issue TLS credentials per installation.

Validate the first interactive session with Windows mstsc and Remmina. Cover TLS certificate verification, valid and invalid credentials, desktop updates, keyboard and mouse input, and teardown. Verify that a rejected connection cannot interact with the session. Reconnect, NLA, and independently running sessions each need dedicated validation before release. Validate audio, clipboard and drive redirection separately.
