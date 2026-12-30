# Router setup, IPv6 and DNS bypasses

The blocker only sees lookups that are sent to it. This page covers how to make
every device on your network use it, why **IPv6 can silently bypass it**, and how to
check the result. The same ideas apply to any router.

> Router menus differ between models and firmware versions (ISPs often supply routers
> from several makers). The names below are the usual ones; look for the closest
> match on your router's admin page (often `http://192.168.1.1`).

> **No internet at home?** Unplug the blocker, wait 10 seconds and plug it in again. Still
> nothing after 2 minutes? Set the router's DNS back to automatic, then turn Wi-Fi off and on
> on your devices.

**Before you start:** write down your router's current DNS setting, or take a photo. You need
it if you ever [stop using the blocker](#7-stop-using-the-blocker).

## 1. Give the blocker a fixed address

The blocker's address must not change, or your devices will lose DNS.

- **In the router (best):** open **LAN → DHCP → Static lease / Address reservation** and
  reserve an address for the blocker. In the router's list of connected devices it should appear as
  `s3adblock`, unless you renamed it. Many routers let you pick it from that list.
- **The router asks for a MAC address?** Copy it from the same list. The dashboard
  doesn't show the blocker's own MAC address. To be sure you have the right entry, compare the
  end: the four characters after `S3-AdBlock-` in the name of the setup Wi-Fi are the last
  four of the MAC address.
- **The router can't do this?** In the dashboard, open _Settings → IP address_ and set _Mode_
  to _Static_. Pick an address outside the router's DHCP range. Then log in at the new address
  within 10 minutes, or the blocker goes back to an automatic one.

## 2. Hand the blocker out as DNS (IPv4)

Best: tell the router's DHCP server to give your devices the blocker as their DNS server.

1. Set **LAN → DHCP server → Primary DNS** to the blocker's address.
2. Leave the secondary DNS **empty**. With a public one such as 8.8.8.8, devices skip the
   blocker whenever they like.
3. **Turn Wi-Fi off and on** on each phone and computer, or restart the router. Devices keep
   their old DNS setting until they reconnect, sometimes for a day.

**The fields are locked?** Some ISP routers do that. On some fibre (GPON) gateways the
customer login shows LAN DNS, the DHCP on/off switch, static DHCP leases, IPv6 LAN DNS and
the WAN settings all greyed out. You can still give the blocker a static address (§1), but
§2 and §3 can't be done there. Your options:

1. **Put your own router behind it.** This works even on a fully locked box: see
   [§2a](#2a-your-own-router-behind-a-locked-isp-router).
2. **Set DNS on each device** you care about (Wi-Fi settings → IP/DNS → manual).
3. **Turn off the router's DHCP server** and run DHCP elsewhere (another router in
   access-point mode, or a small server). The blocker does not run a DHCP server yet; see the
   [roadmap](../README.md#roadmap).
4. **Point only the router's WAN/Internet DNS** at the blocker. Your devices then still ask
   the router, which asks the blocker. This works, but every lookup appears to come from the
   router, so the dashboard's statistics and bans show one device. The whole network also
   shares one device's share of lookups waiting for an answer (16 at a time; plenty for a
   household, but a burst during an internet hiccup can see a few more errors than with
   options 1 to 3).

### 2a. Your own router behind a locked ISP router

Leave the ISP router as it is and plug a second router's **WAN/Internet** port into
one of its LAN ports. The second router runs its own network, which you fully control:

1. Second router: **Router** mode (not access point), internet type **Dynamic IP**.
2. Join the blocker to the second router's Wi-Fi (dashboard _Device → Maintenance → Forget Wi-Fi_, or hold
   BOOT for 10 seconds while it runs and let go, then pick the new network on its setup page).
3. Reserve the blocker's address in the second router's DHCP settings ([§1](#1-give-the-blocker-a-fixed-address)).
4. Make that router hand out the blocker as DNS, with no secondary DNS.
5. Turn off IPv6 on the second router.
6. Move your devices to the second router's Wi-Fi; plug wired devices into it too.
   Anything left on the ISP router's Wi-Fi or ports still uses the ISP's DNS.

Example, a typical TP-Link home router behind a locked ISP gateway: its DHCP page
has no DNS fields, but it passes its own internet DNS to clients, so step 4 is
_Network → Internet → Advanced → Use the Following DNS Addresses_ = the blocker's IP.
Address reservation is under _Network → LAN Settings_, and IPv6 is the _IPv6 Enable_
switch on the Internet page. `s3adblock.local` only resolves on the network the
blocker is on; from elsewhere use its IP. Mesh systems work the same way if they let
you set the DNS their DHCP hands out (TP-Link Deco: _More → Advanced → DHCP Server →
Primary DNS_).

## 3. IPv6: the most common bypass

Many fibre and cable connections are dual-stack. The router announces **its own (or
the ISP's) IPv6 DNS servers** to clients through router advertisements (RDNSS) and
DHCPv6. Phones and laptops happily use those for some or all lookups, so ads load
even though IPv4 DNS points at the blocker.

The blocker answers DNS over IPv4 only (it blocks AAAA lookups that reach it, but it
cannot stop clients from asking a different IPv6 server). The blocker is designed
for home networks, where IPv4 alone is sufficient, so option B is a safe choice. Pick
one of these:

| Option                                                    | How                                                                                                            | Trade-off                                                         |
| --------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------- |
| **A. Stop advertising IPv6 DNS** (preferred if available) | In the router's IPv6/LAN settings, disable "DNS server" / "RDNSS" / "DHCPv6 DNS", or set the IPv6 DNS to none. | Keeps IPv6 connectivity; not every router offers it.              |
| **B. Disable IPv6 on the LAN**                            | **IPv6 → LAN** (or **Network → IPv6**) → disable, or set the WAN connection to IPv4 only.                      | Simple and reliable; loses IPv6 (most sites work fine over IPv4). |
| **C. Per device**                                         | Turn off IPv6 on the device, or set its IPv6 DNS manually to nothing / a blocked address.                      | Only covers the devices you change.                               |

ISP-managed routers sometimes get settings re-applied remotely or after a firmware
update or reset: re-check after any router change.

## 4. Browser and OS "secure DNS"

Encrypted DNS built into browsers and phones talks to a public resolver directly,
skipping your network's DNS.

- **Firefox:** the blocker answers Firefox's canary domain
  (`use-application-dns.net`) with NXDOMAIN, which tells Firefox not to enable its
  automatic DoH. If a user turned DoH on manually (Settings → Privacy → DNS over
  HTTPS → "Max protection"), Firefox bypasses the blocker by design.
- **Chrome / Edge:** "Use secure DNS" set to "With your current service provider"
  only upgrades when the system resolver is a known DoH provider (the blocker is
  not), so it keeps using the blocker. A custom provider chosen there bypasses it.
- **Android:** Settings → Network → **Private DNS** must be **Off** or **Automatic**.
  A hostname there (e.g. `dns.google`) bypasses the blocker.
- **Apple devices:** iCloud Private Relay bypasses local DNS for Safari. The
  dashboard setting _Disable iCloud Private Relay on this network_ answers Apple's
  opt-out domains so devices fall back to normal DNS (off by default).

## 5. Devices with hard-coded DNS

Some smart TVs, streaming sticks and apps ignore DHCP and use fixed resolvers such as
8.8.8.8, or DNS-over-HTTPS. Only a router firewall rule can stop that (block or
redirect outbound port 53/853 except from the blocker). Many ISP routers don't
support such rules.

## 6. Check that it works

**Without any tools:** open the dashboard's _Clients_ tab. Then, on your phone, open a website
you haven't visited today. The phone's address should appear in the table within about 10 seconds.
(You find that address in the phone's Wi-Fi settings.) A device that never appears there, or
shows almost no lookups, uses some other DNS server: turn its Wi-Fi off and on first, then
check [§3](#3-ipv6-the-most-common-bypass), [§4](#4-browser-and-os-secure-dns) and
[§5](#5-devices-with-hard-coded-dns).

**From a terminal** on a computer in your network:

```bash
# Which DNS servers is this machine using?
scutil --dns | grep nameserver          # macOS
ipconfig /all                           # Windows (look for "DNS Servers", IPv4 and IPv6)
resolvectl status                       # Linux (systemd-resolved)

# Blocked names come back as 0.0.0.0 / :: from the blocker
nslookup doubleclick.net                # should show the blocker's IP as Server, 0.0.0.0 as Address
dig doubleclick.net AAAA                # ::  (with the blocker as server)
dig @<blocker-ip> example.com +short    # a real answer

# Is anything reaching another resolver over IPv6?
dig -6 doubleclick.net                  # if this returns a real ad-server address, IPv6 DNS bypasses the blocker
```

## 7. Stop using the blocker

While the router points at the blocker, your home has no working internet without it. So
change the router first:

1. In your router, set DNS back to automatic, or to what you wrote down before. If you turned
   off IPv6 or its DNS (§3), turn that on again.
2. Turn Wi-Fi off and on on your devices. If you typed the blocker's address into a device by
   hand, set its DNS back to automatic too.
3. Now unplug the board.

Giving it away? [Erase it first](../README.md#stop-using-the-blocker).
