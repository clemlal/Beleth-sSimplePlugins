# How Beleth Network talks

For people who want to know what the plugin does on their network, or write something that talks to it.

## In short

- Nothing is sent, and no port is open, until you choose Send or Receive.
- Audio only goes to receivers that asked for it, on the same channel.
- Every packet has a time to live of 1, so no router passes it on. It cannot reach the internet.
- **It is not encrypted and has no password.** Anyone on the same network can listen to a channel that is being sent. Do not
  use it on a network you do not trust.

## Finding each other

A receiver opens any free UDP port and sends a call from it once a second. The call goes to a multicast group and to the
computer itself, both on the port of the channel:

| | Channel 1 | Channel *n* |
| --- | --- | --- |
| Group | 239.255.66.1 | 239.255.66.*n* |
| Port | 41201 | 41200 + *n* |

The call is one line of text, with a random number that identifies the receiver, in eight hexadecimal digits:

```
BELETH-LINK 1 5f03a9c1 1
```

The first `1` is the version of this protocol, the last one the channel.

A sender answers each call, to the address it came from, with a session description
([RFC 8866](https://www.rfc-editor.org/rfc/rfc8866)):

```
v=0
o=- 305419896 1 IN IP4 0.0.0.0
s=Beleth Network
c=IN IP4 0.0.0.0
t=0 0
m=audio 53122 RTP/AVP 97
a=rtpmap:97 L24/48000/2
a=ssrc:305419896
```

A receiver that stops calling is forgotten after 3.5 seconds. A sender serves at most 16 receivers.

## Audio

RTP packets ([RFC 3550](https://www.rfc-editor.org/rfc/rfc3550)) with 24-bit linear audio, "L24"
([RFC 3190](https://www.rfc-editor.org/rfc/rfc3190)):

- Stereo, 120 samples per side in each packet, at the sample rate of the sender.
- Payload type 97. The source number (SSRC) is the one in the description.
- About 2.4 Mbit/s for each receiver at 48 kHz.

Our receiver takes packets of up to 240 samples, puts late ones in their place and leaves silence for lost ones. It does not
ask for them again. When several senders share a channel, it plays the first one until that one falls silent for half a
second.

The packets are standard, but the way to find each other is ours. Other RTP or AES67 programs will not discover a channel by
themselves.

## Clocks and delay

Two computers never run at exactly the same speed. The receiver watches how much audio is waiting and plays up to 0.1 %
faster or slower to keep it steady, which is less than two cents. It also converts between sample rates.

The delay is the Buffer setting, plus the audio buffers of both DAWs, plus up to 5 ms to fill and send packets. By cable,
10 to 20 ms is a sensible start. Wi-Fi sends packets in bunches and usually needs 60 ms or more. If the window counts lost
packets or the sound stutters, raise the buffer. DAWs do not compensate this delay, as they cannot know it.

## When nothing arrives

- Both sides need the same channel and the same network. Guest networks often keep devices apart.
- macOS 15 and later asks whether the DAW may use the local network. The switch is in System Settings, Privacy & Security,
  Local Network.
- Windows asks whether the DAW may pass the firewall. Allow private networks.
- Some Wi-Fi access points block multicast.
- Hosts that run plugins in a sandbox, such as GarageBand, may not let them use the network at all.

## For tests

With the environment variable `BELETH_NETWORK_LOCAL` set, the plugin only uses the loopback address, so it never talks to
another computer. Our tests set it. Set it as well when you run a plugin validator, because those try every setting,
including Send.
