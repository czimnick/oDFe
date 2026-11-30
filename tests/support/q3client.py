#!/usr/bin/env python3
"""Minimal headless Quake 3 client used by the recordsystem end-to-end tests.

It speaks just enough of the Q3 network protocol to join a dedicated server as
a fake player: challenge/connect handshake, gamestate, snapshots, reliable
server commands, and usercmds at a fixed rate.  Pure Python 3 stdlib.

Protocol reference (engine source, branch recordsystem):
  code/client/cl_main.c    CL_CheckForResend, CL_ConnectionlessPacket
  code/client/cl_input.c   CL_WritePacket, MSG_WriteDeltaUsercmdKey key
  code/client/cl_net_chan.c CL_Netchan_Encode/Decode (protocol 68 XOR)
  code/client/cl_parse.c   CL_ParseServerMessage, gamestate, snapshot
  code/qcommon/net_chan.c  Netchan_Transmit/Process (fragments)
  code/qcommon/msg.c       bit stream, delta entity/playerstate
  code/qcommon/huffman_static.c  HuffmanEncoderTable/HuffmanDecoderTable

We connect with protocol 68 (OLD_PROTOCOL_VERSION) so the server uses the
"compat" stream: no message checksums on the packet header and the
XOR obfuscation of cl_net_chan.c/sv_net_chan.c.  That is the simplest protocol
the server accepts (see SV_DirectConnect: cl_proto <= OLD_PROTOCOL_VERSION
selects compat mode).
"""

import argparse
import random
import re
import select
import signal
import socket
import struct
import sys
import time

PROTOCOL = 68

SVC_NOP = 1
SVC_GAMESTATE = 2
SVC_CONFIGSTRING = 3
SVC_BASELINE = 4
SVC_SERVER_COMMAND = 5
SVC_DOWNLOAD = 6
SVC_SNAPSHOT = 7
SVC_EOF = 8

CLC_MOVE = 2
CLC_CLIENT_COMMAND = 4
CLC_EOF = 5

MAX_RELIABLE_COMMANDS = 64
MAX_RELIABLE_MASK = MAX_RELIABLE_COMMANDS - 1
PACKET_BACKUP = 32
PACKET_MASK = PACKET_BACKUP - 1
GENTITYNUM_BITS = 10
MAX_PACKETLEN = 1400
FRAGMENT_SIZE = MAX_PACKETLEN - 100
FRAGMENT_BIT = 0x80000000
MAX_STRING_CHARS = 1024
MAX_CONFIGSTRINGS = 1024
CS_SERVERINFO = 0
CS_SYSTEMINFO = 1
FLOAT_INT_BITS = 13
FLOAT_INT_BIAS = 1 << (FLOAT_INT_BITS - 1)
MAX_STATS = 16
MAX_PERSISTANT = 16
MAX_WEAPONS = 16
MAX_POWERUPS = 16

# usercmd pacing: one usercmd per packet, 125 Hz like the real client default
USERCMD_INTERVAL = 0.008
# connect packet retry interval (CL_CheckForResend uses 5s, we are impatient)
CONNECT_RETRY = 0.25

# netField_t tables from code/qcommon/msg.c: (name, bits), bits == 0 means float
ENTITY_STATE_FIELDS = (
    ('pos.trTime', 32),
    ('pos.trBase[0]', 0),
    ('pos.trBase[1]', 0),
    ('pos.trDelta[0]', 0),
    ('pos.trDelta[1]', 0),
    ('pos.trBase[2]', 0),
    ('apos.trBase[1]', 0),
    ('pos.trDelta[2]', 0),
    ('apos.trBase[0]', 0),
    ('event', 10),
    ('angles2[1]', 0),
    ('eType', 8),
    ('torsoAnim', 8),
    ('eventParm', 8),
    ('legsAnim', 8),
    ('groundEntityNum', GENTITYNUM_BITS),
    ('pos.trType', 8),
    ('eFlags', 19),
    ('otherEntityNum', GENTITYNUM_BITS),
    ('weapon', 8),
    ('clientNum', 8),
    ('angles[1]', 0),
    ('pos.trDuration', 32),
    ('apos.trType', 8),
    ('origin[0]', 0),
    ('origin[1]', 0),
    ('origin[2]', 0),
    ('solid', 24),
    ('powerups', MAX_POWERUPS),
    ('modelindex', 8),
    ('otherEntityNum2', GENTITYNUM_BITS),
    ('loopSound', 8),
    ('generic1', 8),
    ('origin2[2]', 0),
    ('origin2[0]', 0),
    ('origin2[1]', 0),
    ('modelindex2', 8),
    ('angles[0]', 0),
    ('time', 32),
    ('apos.trTime', 32),
    ('apos.trDuration', 32),
    ('apos.trBase[2]', 0),
    ('apos.trDelta[0]', 0),
    ('apos.trDelta[1]', 0),
    ('apos.trDelta[2]', 0),
    ('time2', 32),
    ('angles[2]', 0),
    ('angles2[0]', 0),
    ('angles2[2]', 0),
    ('constantLight', 32),
    ('frame', 16),
)

PLAYER_STATE_FIELDS = (
    ('commandTime', 32),
    ('origin[0]', 0),
    ('origin[1]', 0),
    ('bobCycle', 8),
    ('velocity[0]', 0),
    ('velocity[1]', 0),
    ('viewangles[1]', 0),
    ('viewangles[0]', 0),
    ('weaponTime', -16),
    ('origin[2]', 0),
    ('velocity[2]', 0),
    ('legsTimer', 8),
    ('pm_time', -16),
    ('eventSequence', 16),
    ('torsoAnim', 8),
    ('movementDir', 4),
    ('events[0]', 8),
    ('legsAnim', 8),
    ('events[1]', 8),
    ('pm_flags', 16),
    ('groundEntityNum', GENTITYNUM_BITS),
    ('weaponstate', 4),
    ('eFlags', 16),
    ('externalEvent', 10),
    ('gravity', 16),
    ('speed', 16),
    ('delta_angles[1]', 16),
    ('externalEventParm', 8),
    ('viewheight', -8),
    ('damageEvent', 8),
    ('damageYaw', 8),
    ('damagePitch', 8),
    ('damageCount', 8),
    ('generic1', 8),
    ('pm_type', 8),
    ('delta_angles[0]', 16),
    ('delta_angles[2]', 16),
    ('torsoTimer', 12),
    ('eventParms[0]', 8),
    ('eventParms[1]', 8),
    ('clientNum', 8),
    ('weapon', 5),
    ('viewangles[2]', 0),
    ('grapplePoint[0]', 0),
    ('grapplePoint[1]', 0),
    ('grapplePoint[2]', 0),
    ('jumppad_ent', GENTITYNUM_BITS),
    ('loopSound', 16),
)

# HuffmanEncoderTable (256 entries) and HuffmanDecoderTable (2048 entries) of
# code/qcommon/huffman_static.c.  Encoder entry: low 4 bits = code length,
# bits 4..14 = code.  Decoder entry: low 8 bits = symbol, high 8 bits = length.
HUFFMAN_ENCODER = (
    34, 437, 1159, 1735, 2584, 280, 263, 1014, 341, 839, 1687, 183, 311, 726, 920, 2761,
    599, 1417, 7945, 8073, 7642, 16186, 8890, 12858, 3913, 6362, 2746, 13882, 7866, 1080, 1273, 3400,
    886, 3386, 1097, 11482, 15450, 16282, 12506, 15578, 2377, 6858, 826, 330, 10010, 12042, 8009, 1928,
    631, 3128, 3832, 6521, 1336, 2840, 217, 5657, 121, 3865, 6553, 6426, 4666, 3017, 5193, 7994,
    3320, 1287, 1991, 71, 536, 1304, 2057, 1801, 5081, 1594, 11642, 14106, 6617, 10938, 7290, 13114,
    4809, 2522, 5818, 14010, 7482, 5914, 7738, 9018, 3450, 11450, 5897, 2697, 3193, 4185, 3769, 3464,
    3897, 968, 6841, 6393, 2425, 775, 1048, 5369, 454, 648, 3033, 3145, 2440, 2297, 200, 2872,
    2136, 2248, 1144, 1944, 1431, 1031, 376, 408, 1208, 3608, 2616, 1848, 1784, 1671, 135, 1623,
    502, 663, 1223, 2007, 248, 2104, 24, 2168, 1656, 3704, 1400, 1864, 7353, 7241, 2073, 1241,
    4889, 5690, 6153, 15738, 698, 5210, 1722, 986, 12986, 3994, 3642, 9306, 4794, 794, 16058, 7066,
    4425, 8090, 4922, 714, 11738, 7194, 12762, 7450, 5001, 1562, 11834, 13402, 9914, 3290, 3258, 5338,
    905, 15386, 9178, 15306, 3162, 15050, 15930, 10650, 15674, 8522, 8250, 7114, 10714, 14362, 9786, 2266,
    1352, 4153, 1496, 518, 151, 15482, 12410, 2952, 7961, 8906, 1114, 58, 4570, 7258, 13530, 474,
    9, 15258, 3546, 6170, 4314, 2970, 7386, 14666, 7130, 6474, 14554, 5514, 15322, 3098, 15834, 3978,
    3353, 2329, 2458, 12170, 570, 1818, 11578, 14618, 1175, 8986, 4218, 9754, 8762, 392, 8282, 11290,
    7546, 3850, 11354, 12298, 15642, 14986, 8666, 20491, 90, 13706, 12186, 6794, 11162, 10458, 759, 582,
)

HUFFMAN_DECODER = (
    2512, 2182, 512, 2763, 1859, 2808, 512, 2360, 1918, 1988, 512, 1803, 2158, 2358, 512, 2180,
    1798, 2053, 512, 1804, 2603, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2767, 512, 1664,
    1731, 2116, 512, 2788, 1791, 1808, 512, 1840, 2153, 1921, 512, 2708, 2723, 1549, 512, 2046,
    1893, 2717, 512, 2602, 1801, 1288, 512, 1568, 2480, 2062, 512, 1281, 2145, 2711, 512, 1543,
    1909, 2150, 512, 2077, 2338, 2762, 512, 2162, 1794, 2024, 512, 2168, 1922, 2447, 512, 2334,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2321, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2729, 512, 2633, 1791, 1919, 512, 2184, 1917, 1802, 512, 2710, 1795, 1549, 512, 2172,
    2375, 2789, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2374, 2446, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2751, 512, 2413,
    1798, 2529, 512, 1804, 2344, 1288, 512, 2404, 2156, 2786, 512, 1281, 1640, 2641, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2395, 1921, 512, 2586, 2319, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2773, 512, 1281, 2365, 2410, 512, 1543,
    1909, 2781, 512, 2097, 2411, 2740, 512, 2396, 1794, 2024, 512, 2734, 1922, 2733, 512, 2112,
    1857, 2528, 512, 2593, 2079, 1288, 512, 2648, 2143, 1908, 512, 1281, 1640, 2770, 512, 1664,
    1731, 2169, 512, 2714, 1791, 1919, 512, 2185, 1917, 1802, 512, 2398, 1795, 1549, 512, 2098,
    2801, 2361, 512, 2400, 2328, 1288, 512, 1568, 2783, 2713, 512, 1281, 1858, 1923, 512, 1543,
    2816, 2182, 512, 2497, 1859, 2397, 512, 2794, 1918, 1988, 512, 1803, 2158, 2772, 512, 2180,
    1798, 2053, 512, 1804, 2464, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2764, 512, 1664,
    1731, 2116, 512, 2620, 1791, 1808, 512, 1840, 2153, 1921, 512, 2716, 2384, 1549, 512, 2046,
    1893, 2448, 512, 2722, 1801, 1288, 512, 1568, 2472, 2062, 512, 1281, 2145, 2376, 512, 1543,
    1909, 2150, 512, 2077, 2366, 2709, 512, 2162, 1794, 2024, 512, 2168, 1922, 2735, 512, 2407,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2779, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2359, 512, 2705, 1791, 1919, 512, 2184, 1917, 1802, 512, 2642, 1795, 1549, 512, 2172,
    2394, 2645, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2450, 2771, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2585, 512, 2403,
    1798, 2619, 512, 1804, 2777, 1288, 512, 2355, 2156, 2362, 512, 1281, 1640, 2380, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2811, 1921, 512, 2402, 2601, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2719, 512, 1281, 2747, 2776, 512, 1543,
    1909, 2725, 512, 2097, 2445, 2765, 512, 2638, 1794, 2024, 512, 2444, 1922, 2774, 512, 2112,
    1857, 2727, 512, 2644, 2079, 1288, 512, 2800, 2143, 1908, 512, 1281, 1640, 2580, 512, 1664,
    1731, 2169, 512, 2646, 1791, 1919, 512, 2185, 1917, 1802, 512, 2588, 1795, 1549, 512, 2098,
    2322, 2504, 512, 2623, 2350, 1288, 512, 1568, 2323, 2721, 512, 1281, 1858, 1923, 512, 1543,
    2512, 2182, 512, 2746, 1859, 2798, 512, 2360, 1918, 1988, 512, 1803, 2158, 2358, 512, 2180,
    1798, 2053, 512, 1804, 2745, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2806, 512, 1664,
    1731, 2116, 512, 2796, 1791, 1808, 512, 1840, 2153, 1921, 512, 2582, 2761, 1549, 512, 2046,
    1893, 2793, 512, 2647, 1801, 1288, 512, 1568, 2480, 2062, 512, 1281, 2145, 2738, 512, 1543,
    1909, 2150, 512, 2077, 2338, 2715, 512, 2162, 1794, 2024, 512, 2168, 1922, 2447, 512, 2334,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2321, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2795, 512, 2750, 1791, 1919, 512, 2184, 1917, 1802, 512, 2732, 1795, 1549, 512, 2172,
    2375, 2604, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2374, 2446, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2813, 512, 2413,
    1798, 2529, 512, 1804, 2344, 1288, 512, 2404, 2156, 2743, 512, 1281, 1640, 2748, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2395, 1921, 512, 2637, 2319, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2812, 512, 1281, 2365, 2410, 512, 1543,
    1909, 2799, 512, 2097, 2411, 2802, 512, 2396, 1794, 2024, 512, 2649, 1922, 2595, 512, 2112,
    1857, 2528, 512, 2790, 2079, 1288, 512, 2634, 2143, 1908, 512, 1281, 1640, 2724, 512, 1664,
    1731, 2169, 512, 2730, 1791, 1919, 512, 2185, 1917, 1802, 512, 2398, 1795, 1549, 512, 2098,
    2605, 2361, 512, 2400, 2328, 1288, 512, 1568, 2787, 2810, 512, 1281, 1858, 1923, 512, 1543,
    2803, 2182, 512, 2497, 1859, 2397, 512, 2758, 1918, 1988, 512, 1803, 2158, 2598, 512, 2180,
    1798, 2053, 512, 1804, 2464, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2726, 512, 1664,
    1731, 2116, 512, 2583, 1791, 1808, 512, 1840, 2153, 1921, 512, 2712, 2384, 1549, 512, 2046,
    1893, 2448, 512, 2639, 1801, 1288, 512, 1568, 2472, 2062, 512, 1281, 2145, 2376, 512, 1543,
    1909, 2150, 512, 2077, 2366, 2731, 512, 2162, 1794, 2024, 512, 2168, 1922, 2766, 512, 2407,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2809, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2359, 512, 2587, 1791, 1919, 512, 2184, 1917, 1802, 512, 2643, 1795, 1549, 512, 2172,
    2394, 2635, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2450, 2749, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2778, 512, 2403,
    1798, 2791, 512, 1804, 2775, 1288, 512, 2355, 2156, 2362, 512, 1281, 1640, 2380, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2805, 1921, 512, 2402, 2741, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2769, 512, 1281, 2739, 2780, 512, 1543,
    1909, 2737, 512, 2097, 2445, 2596, 512, 2757, 1794, 2024, 512, 2444, 1922, 2599, 512, 2112,
    1857, 2804, 512, 2744, 2079, 1288, 512, 2707, 2143, 1908, 512, 1281, 1640, 2782, 512, 1664,
    1731, 2169, 512, 2742, 1791, 1919, 512, 2185, 1917, 1802, 512, 2718, 1795, 1549, 512, 2098,
    2322, 2504, 512, 2581, 2350, 1288, 512, 1568, 2323, 2597, 512, 1281, 1858, 1923, 512, 1543,
    2512, 2182, 512, 2763, 1859, 2808, 512, 2360, 1918, 1988, 512, 1803, 2158, 2358, 512, 2180,
    1798, 2053, 512, 1804, 2603, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2767, 512, 1664,
    1731, 2116, 512, 2788, 1791, 1808, 512, 1840, 2153, 1921, 512, 2708, 2723, 1549, 512, 2046,
    1893, 2717, 512, 2602, 1801, 1288, 512, 1568, 2480, 2062, 512, 1281, 2145, 2711, 512, 1543,
    1909, 2150, 512, 2077, 2338, 2762, 512, 2162, 1794, 2024, 512, 2168, 1922, 2447, 512, 2334,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2321, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2729, 512, 2633, 1791, 1919, 512, 2184, 1917, 1802, 512, 2710, 1795, 1549, 512, 2172,
    2375, 2789, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2374, 2446, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2751, 512, 2413,
    1798, 2529, 512, 1804, 2344, 1288, 512, 2404, 2156, 2786, 512, 1281, 1640, 2641, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2395, 1921, 512, 2586, 2319, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2773, 512, 1281, 2365, 2410, 512, 1543,
    1909, 2781, 512, 2097, 2411, 2740, 512, 2396, 1794, 2024, 512, 2734, 1922, 2733, 512, 2112,
    1857, 2528, 512, 2593, 2079, 1288, 512, 2648, 2143, 1908, 512, 1281, 1640, 2770, 512, 1664,
    1731, 2169, 512, 2714, 1791, 1919, 512, 2185, 1917, 1802, 512, 2398, 1795, 1549, 512, 2098,
    2801, 2361, 512, 2400, 2328, 1288, 512, 1568, 2783, 2713, 512, 1281, 1858, 1923, 512, 1543,
    3063, 2182, 512, 2497, 1859, 2397, 512, 2794, 1918, 1988, 512, 1803, 2158, 2772, 512, 2180,
    1798, 2053, 512, 1804, 2464, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2764, 512, 1664,
    1731, 2116, 512, 2620, 1791, 1808, 512, 1840, 2153, 1921, 512, 2716, 2384, 1549, 512, 2046,
    1893, 2448, 512, 2722, 1801, 1288, 512, 1568, 2472, 2062, 512, 1281, 2145, 2376, 512, 1543,
    1909, 2150, 512, 2077, 2366, 2709, 512, 2162, 1794, 2024, 512, 2168, 1922, 2735, 512, 2407,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2779, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2359, 512, 2705, 1791, 1919, 512, 2184, 1917, 1802, 512, 2642, 1795, 1549, 512, 2172,
    2394, 2645, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2450, 2771, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2585, 512, 2403,
    1798, 2619, 512, 1804, 2777, 1288, 512, 2355, 2156, 2362, 512, 1281, 1640, 2380, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2811, 1921, 512, 2402, 2601, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2719, 512, 1281, 2747, 2776, 512, 1543,
    1909, 2725, 512, 2097, 2445, 2765, 512, 2638, 1794, 2024, 512, 2444, 1922, 2774, 512, 2112,
    1857, 2727, 512, 2644, 2079, 1288, 512, 2800, 2143, 1908, 512, 1281, 1640, 2580, 512, 1664,
    1731, 2169, 512, 2646, 1791, 1919, 512, 2185, 1917, 1802, 512, 2588, 1795, 1549, 512, 2098,
    2322, 2504, 512, 2623, 2350, 1288, 512, 1568, 2323, 2721, 512, 1281, 1858, 1923, 512, 1543,
    2512, 2182, 512, 2746, 1859, 2798, 512, 2360, 1918, 1988, 512, 1803, 2158, 2358, 512, 2180,
    1798, 2053, 512, 1804, 2745, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2806, 512, 1664,
    1731, 2116, 512, 2796, 1791, 1808, 512, 1840, 2153, 1921, 512, 2582, 2761, 1549, 512, 2046,
    1893, 2793, 512, 2647, 1801, 1288, 512, 1568, 2480, 2062, 512, 1281, 2145, 2738, 512, 1543,
    1909, 2150, 512, 2077, 2338, 2715, 512, 2162, 1794, 2024, 512, 2168, 1922, 2447, 512, 2334,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2321, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2795, 512, 2750, 1791, 1919, 512, 2184, 1917, 1802, 512, 2732, 1795, 1549, 512, 2172,
    2375, 2604, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2374, 2446, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2813, 512, 2413,
    1798, 2529, 512, 1804, 2344, 1288, 512, 2404, 2156, 2743, 512, 1281, 1640, 2748, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2395, 1921, 512, 2637, 2319, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2812, 512, 1281, 2365, 2410, 512, 1543,
    1909, 2799, 512, 2097, 2411, 2802, 512, 2396, 1794, 2024, 512, 2649, 1922, 2595, 512, 2112,
    1857, 2528, 512, 2790, 2079, 1288, 512, 2634, 2143, 1908, 512, 1281, 1640, 2724, 512, 1664,
    1731, 2169, 512, 2730, 1791, 1919, 512, 2185, 1917, 1802, 512, 2398, 1795, 1549, 512, 2098,
    2605, 2361, 512, 2400, 2328, 1288, 512, 1568, 2787, 2810, 512, 1281, 1858, 1923, 512, 1543,
    2803, 2182, 512, 2497, 1859, 2397, 512, 2758, 1918, 1988, 512, 1803, 2158, 2598, 512, 2180,
    1798, 2053, 512, 1804, 2464, 1288, 512, 2166, 2285, 2167, 512, 1281, 1640, 2726, 512, 1664,
    1731, 2116, 512, 2583, 1791, 1808, 512, 1840, 2153, 1921, 512, 2712, 2384, 1549, 512, 2046,
    1893, 2448, 512, 2639, 1801, 1288, 512, 1568, 2472, 2062, 512, 1281, 2145, 2376, 512, 1543,
    1909, 2150, 512, 2077, 2366, 2731, 512, 2162, 1794, 2024, 512, 2168, 1922, 2766, 512, 2407,
    1857, 2117, 512, 2100, 2240, 1288, 512, 2186, 2809, 1908, 512, 1281, 1640, 2242, 512, 1664,
    1731, 2359, 512, 2587, 1791, 1919, 512, 2184, 1917, 1802, 512, 2643, 1795, 1549, 512, 2172,
    2394, 2635, 512, 2171, 2187, 1288, 512, 1568, 2095, 2163, 512, 1281, 1858, 1923, 512, 1543,
    2450, 2749, 512, 2181, 1859, 2160, 512, 2183, 1918, 1988, 512, 1803, 2161, 2778, 512, 2403,
    1798, 2791, 512, 1804, 2775, 1288, 512, 2355, 2156, 2362, 512, 1281, 1640, 2380, 512, 1664,
    1731, 2052, 512, 2170, 1791, 1808, 512, 1840, 2805, 1921, 512, 2402, 2741, 1549, 512, 2046,
    1893, 2101, 512, 2159, 1801, 1288, 512, 1568, 2247, 2769, 512, 1281, 2739, 2780, 512, 1543,
    1909, 2737, 512, 2097, 2445, 2596, 512, 2757, 1794, 2024, 512, 2444, 1922, 2599, 512, 2112,
    1857, 2804, 512, 2744, 2079, 1288, 512, 2707, 2143, 1908, 512, 1281, 1640, 2782, 512, 1664,
    1731, 2169, 512, 2742, 1791, 1919, 512, 2185, 1917, 1802, 512, 2718, 1795, 1549, 512, 2098,
    2322, 2504, 512, 2581, 2350, 1288, 512, 1568, 2323, 2597, 512, 1281, 1858, 1923, 512, 1543,
)



# Adaptive Huffman coder of code/qcommon/huffman.c.  NET_OutOfBandCompress uses
# it for the "connect" packet, everything else uses the static tables above.
NYT = 256
INTERNAL_NODE = 257


class _HuffNode:
    __slots__ = ('left', 'right', 'parent', 'next', 'prev', 'head', 'weight', 'symbol')

    def __init__(self):
        self.left = None
        self.right = None
        self.parent = None
        self.next = None
        self.prev = None
        self.head = None
        self.weight = 0
        self.symbol = 0


class _Head:
    """node_t **head of huffman.c: a shared 'highest ranked node' cell."""

    __slots__ = ('node',)

    def __init__(self):
        self.node = None


def _huff_swap(tree, node1, node2):
    par1 = node1.parent
    par2 = node2.parent
    if par1 is not None:
        if par1.left is node1:
            par1.left = node2
        else:
            par1.right = node2
    else:
        tree[0] = node2
    if par2 is not None:
        if par2.left is node2:
            par2.left = node1
        else:
            par2.right = node1
    else:
        tree[0] = node1
    node1.parent = par2
    node2.parent = par1


def _huff_swaplist(node1, node2):
    par1 = node1.next
    node1.next = node2.next
    node2.next = par1
    par1 = node1.prev
    node1.prev = node2.prev
    node2.prev = par1
    if node1.next is node1:
        node1.next = node2
    if node2.next is node2:
        node2.next = node1
    if node1.next is not None:
        node1.next.prev = node1
    if node2.next is not None:
        node2.next.prev = node2
    if node1.prev is not None:
        node1.prev.next = node1
    if node2.prev is not None:
        node2.prev.next = node2


def _huff_increment(tree, node):
    if node is None:
        return
    if node.next is not None and node.next.weight == node.weight:
        lnode = node.head.node
        if lnode is not node.parent:
            _huff_swap(tree, lnode, node)
        _huff_swaplist(lnode, node)
    if node.prev is not None and node.prev.weight == node.weight:
        node.head.node = node.prev
    else:
        node.head.node = None
        node.head = None
    node.weight += 1
    if node.next is not None and node.next.weight == node.weight:
        node.head = node.next.head
    else:
        node.head = _Head()
        node.head.node = node
    if node.parent is not None:
        _huff_increment(tree, node.parent)
        if node.prev is node.parent:
            _huff_swaplist(node, node.parent)
            if node.head.node is node:
                node.head.node = node.parent


def _huff_add_ref(huff, symbol):
    if huff['loc'][symbol] is None:
        tnode = _HuffNode()
        tnode2 = _HuffNode()

        tnode2.symbol = INTERNAL_NODE
        tnode2.weight = 1
        tnode2.next = huff['lhead'].next
        if huff['lhead'].next is not None:
            huff['lhead'].next.prev = tnode2
            if huff['lhead'].next.weight == 1:
                tnode2.head = huff['lhead'].next.head
            else:
                tnode2.head = _Head()
                tnode2.head.node = tnode2
        else:
            tnode2.head = _Head()
            tnode2.head.node = tnode2
        huff['lhead'].next = tnode2
        tnode2.prev = huff['lhead']

        tnode.symbol = symbol
        tnode.weight = 1
        tnode.next = huff['lhead'].next
        if huff['lhead'].next is not None:
            huff['lhead'].next.prev = tnode
            if huff['lhead'].next.weight == 1:
                tnode.head = huff['lhead'].next.head
            else:
                tnode.head = _Head()
                tnode.head.node = tnode2
        else:
            tnode.head = _Head()
            tnode.head.node = tnode
        huff['lhead'].next = tnode
        tnode.prev = huff['lhead']
        tnode.left = tnode.right = None

        if huff['lhead'].parent is not None:
            if huff['lhead'].parent.left is huff['lhead']:
                huff['lhead'].parent.left = tnode2
            else:
                huff['lhead'].parent.right = tnode2
        else:
            huff['tree'][0] = tnode2

        tnode2.right = tnode
        tnode2.left = huff['lhead']
        tnode2.parent = huff['lhead'].parent
        huff['lhead'].parent = tnode.parent = tnode2
        huff['loc'][symbol] = tnode
        _huff_increment(huff['tree'], tnode2.parent)
    else:
        _huff_increment(huff['tree'], huff['loc'][symbol])


def _huff_send(node, child, bits):
    if node.parent is not None:
        _huff_send(node.parent, node, bits)
    if child is not None:
        bits.append(1 if node.right is child else 0)


def _huff_transmit(huff, symbol, bits):
    if huff['loc'][symbol] is None:
        _huff_transmit(huff, NYT, bits)
        for i in range(7, -1, -1):
            bits.append((symbol >> i) & 1)
    else:
        _huff_send(huff['loc'][symbol], None, bits)


def huff_compress(data):
    """Huff_Compress() of huffman.c: 16 bit size prefix plus the coded symbols."""
    tree = [None]
    root = _HuffNode()
    root.symbol = NYT
    root.weight = 0
    tree[0] = root
    huff = {'tree': tree, 'lhead': root, 'ltail': None, 'loc': [None] * (NYT + 1)}
    huff['loc'][NYT] = root

    bits = []
    size = len(data)
    for byte in data:
        _huff_transmit(huff, byte, bits)
        _huff_add_ref(huff, byte)

    header = bytearray([(size >> 8) & 0xFF, size & 0xFF])
    packed = bytearray()
    value = 0
    count = 0
    for bit in bits:
        value |= bit << count
        count += 1
        if count == 8:
            packed.append(value)
            value = 0
            count = 0
    if count:
        packed.append(value)
    return bytes(header + packed)


class MsgError(Exception):
    pass


class BitWriter:
    """msg_t writer for the non-oob (huffman coded) bit stream of msg.c."""

    def __init__(self):
        self.data = bytearray()
        self.bit = 0

    def put_bit(self, bit):
        index = self.bit >> 3
        if index >= len(self.data):
            self.data.append(0)
        if bit:
            self.data[index] |= 1 << (self.bit & 7)
        self.bit += 1

    def put_symbol(self, symbol):
        entry = HUFFMAN_ENCODER[symbol]
        count = entry & 15
        code = (entry >> 4) & 0x7FF
        for i in range(count):
            self.put_bit((code >> i) & 1)

    def write_bits(self, value, bits):
        if bits < 0:
            bits = -bits
        value &= (1 << bits) - 1
        nbits = bits & 7
        for i in range(nbits):
            self.put_bit((value >> i) & 1)
        i = nbits
        while i < bits:
            self.put_symbol((value >> i) & 0xFF)
            i += 8

    def write_byte(self, value):
        self.write_bits(value & 0xFF, 8)

    def write_long(self, value):
        self.write_bits(value & 0xFFFFFFFF, 32)

    def write_string(self, text):
        for byte in text.encode('latin-1', 'replace'):
            self.write_byte(byte)
        self.write_byte(0)


class BitReader:
    """msg_t reader for the non-oob (huffman coded) bit stream of msg.c."""

    def __init__(self, data, bit=0):
        self.data = data
        self.bit = bit

    def _byte(self, index):
        return self.data[index] if index < len(self.data) else 0

    def get_bit(self, index):
        return (self._byte(index >> 3) >> (index & 7)) & 1

    def get_symbol(self, index):
        code = 0
        for i in range(11):
            code |= self.get_bit(index + i) << i
        entry = HUFFMAN_DECODER[code]
        return entry & 0xFF, entry >> 8

    def read_bits(self, bits):
        signed = bits < 0
        if signed:
            bits = -bits
        value = 0
        index = self.bit
        nbits = bits & 7
        for i in range(nbits):
            value |= self.get_bit(index) << i
            index += 1
        i = nbits
        while i < bits:
            symbol, count = self.get_symbol(index)
            index += count
            value |= symbol << i
            i += 8
        self.bit = index
        if signed and value & (1 << (bits - 1)):
            value -= 1 << bits
        return value

    def read_byte(self):
        return self.read_bits(8)

    def read_short(self):
        return self.read_bits(16)

    def read_long(self):
        value = self.read_bits(32)
        return value - (1 << 32) if value & 0x80000000 else value

    def read_float(self):
        return struct.unpack('<f', struct.pack('<I', self.read_bits(32)))[0]

    def read_data(self, length):
        return bytes(self.read_byte() for _ in range(length))

    def read_string(self, limit=MAX_STRING_CHARS):
        out = []
        while len(out) < limit - 1:
            byte = self.read_byte()
            if byte <= 0:
                break
            if byte == 0x25 or byte > 127:  # '%' and high ascii are translated
                byte = 0x2E
            out.append(byte)
        return bytes(out).decode('latin-1')


def read_delta_entity(reader, base):
    """MSG_ReadDeltaEntity, the entity number has already been consumed."""
    if reader.read_bits(1):  # removed
        return None
    if reader.read_bits(1) == 0:  # no delta, copy the base
        return dict(base or {})
    state = dict(base or {})
    count = reader.read_byte()
    if count > len(ENTITY_STATE_FIELDS):
        raise MsgError('invalid entityState field count %d' % count)
    for name, bits in ENTITY_STATE_FIELDS[:count]:
        if not reader.read_bits(1):
            continue
        if bits == 0:
            if reader.read_bits(1) == 0:
                state[name] = 0.0
            elif reader.read_bits(1) == 0:
                state[name] = float(reader.read_bits(FLOAT_INT_BITS) - FLOAT_INT_BIAS)
            else:
                state[name] = reader.read_float()
        elif reader.read_bits(1) == 0:
            state[name] = 0
        else:
            state[name] = reader.read_bits(bits)
    return state


def read_delta_playerstate(reader, base):
    """MSG_ReadDeltaPlayerstate, including the stats/persistant/ammo arrays."""
    state = dict(base or {})
    count = reader.read_byte()
    if count > len(PLAYER_STATE_FIELDS):
        raise MsgError('invalid playerState field count %d' % count)
    for name, bits in PLAYER_STATE_FIELDS[:count]:
        if not reader.read_bits(1):
            continue
        if bits == 0:
            if reader.read_bits(1) == 0:
                state[name] = float(reader.read_bits(FLOAT_INT_BITS) - FLOAT_INT_BIAS)
            else:
                state[name] = reader.read_float()
        else:
            state[name] = reader.read_bits(bits)

    if reader.read_bits(1):
        if reader.read_bits(1):
            mask = reader.read_bits(MAX_STATS)
            for i in range(MAX_STATS):
                if mask & (1 << i):
                    state['stats[%d]' % i] = reader.read_short()
        if reader.read_bits(1):
            mask = reader.read_bits(MAX_PERSISTANT)
            for i in range(MAX_PERSISTANT):
                if mask & (1 << i):
                    state['persistant[%d]' % i] = reader.read_short()
        if reader.read_bits(1):
            mask = reader.read_bits(MAX_WEAPONS)
            for i in range(MAX_WEAPONS):
                if mask & (1 << i):
                    state['ammo[%d]' % i] = reader.read_short()
        if reader.read_bits(1):
            mask = reader.read_bits(MAX_POWERUPS)
            for i in range(MAX_POWERUPS):
                if mask & (1 << i):
                    state['powerups[%d]' % i] = reader.read_long()
    return state


NULL_USERCMD = {
    'serverTime': 0,
    'angles[0]': 0,
    'angles[1]': 0,
    'angles[2]': 0,
    'forwardmove': 0,
    'rightmove': 0,
    'upmove': 0,
    'buttons': 0,
    'weapon': 0,
}


def write_delta_usercmd(writer, key, old, new):
    """MSG_WriteDeltaUsercmdKey from code/qcommon/msg.c."""
    delta = (new['serverTime'] - old['serverTime']) & 0xFFFFFFFF
    if delta < 256:
        writer.write_bits(1, 1)
        writer.write_bits(delta, 8)
    else:
        writer.write_bits(0, 1)
        writer.write_bits(new['serverTime'], 32)
    names = ('angles[0]', 'angles[1]', 'angles[2]', 'forwardmove', 'rightmove',
             'upmove', 'buttons', 'weapon')
    if all(old[n] == new[n] for n in names):
        writer.write_bits(0, 1)
        return
    key ^= new['serverTime']
    writer.write_bits(1, 1)
    for name, bits in zip(names, (16, 16, 16, 8, 8, 8, 16, 8)):
        if old[name] == new[name]:
            writer.write_bits(0, 1)
        else:
            writer.write_bits(1, 1)
            writer.write_bits(new[name] ^ key, bits)


def msg_hash_key(text, maxlen=32):
    """MSG_HashKey from code/qcommon/msg.c, int32 arithmetic included."""
    value = 0
    for i, char in enumerate(text[:maxlen]):
        code = ord(char)
        if code == 0:
            break
        if code & 0x80 or code == 0x25:
            value += 0x2E * (119 + i)
        else:
            value += code * (119 + i)
        value &= 0xFFFFFFFF
        if value & 0x80000000:
            value -= 1 << 32
    value ^= (value >> 10) ^ (value >> 20)
    value &= 0xFFFFFFFF
    return value - (1 << 32) if value & 0x80000000 else value


def sanitize_command(text):
    """The MSG_ReadString translation both sides apply to reliable commands."""
    return ''.join('.' if (ord(c) == 0x25 or ord(c) > 127) else c for c in text)


def angle_to_short(degrees):
    return int(degrees * 65536.0 / 360.0) & 0xFFFF


def info_value(info, key):
    parts = info.split('\\')
    for i in range(1, len(parts) - 1, 2):
        if parts[i] == key:
            return parts[i + 1]
    return ''


class Q3Client:
    def __init__(self, args):
        self.args = args
        self.address = (socket.gethostbyname(args.host), args.port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('0.0.0.0', 0))
        self.sock.setblocking(False)
        self.qport = self.sock.getsockname()[1] & 0xFFFF
        self.start_time = time.monotonic()

        self.state = 'challenge'
        self.challenge = random.randint(1, 0x7FFFFFFF)
        self.server_id = 0
        self.checksum_feed = 0
        self.client_num = -1
        self.server_message_seq = 0
        self.server_command_seq = 0
        self.server_commands = [''] * MAX_RELIABLE_COMMANDS
        self.reliable_commands = [''] * MAX_RELIABLE_COMMANDS
        self.reliable_seq = 0
        self.reliable_ack = 0
        self.outgoing_sequence = 1
        self.incoming_sequence = 0
        self.fragment_seq = -1
        self.fragment_buffer = bytearray()

        # usercmd stream
        self.usercmd_server_time = 0
        self.usercmd = dict(NULL_USERCMD)
        self.snapshot_time = 0
        self.snapshot_wall = 0.0
        self.snapshots = {}
        self.snapshot_count = 0
        self.active_time = 0.0

        self.connect_time = 0.0
        self.exit_code = None
        self.exit_at = None
        self.disconnect_sent = False
        self.exit_regex = re.compile(args.exit_on) if args.exit_on else None
        self.commands = self._parse_commands(args.cmd)
        # --wait-login: a plain "!login" (device login) holds the command queue until the server
        # says the player is logged in (or denied), so the delays of the commands after it keep
        # their meaning when the login is not instant (it is confirmed out of band, one poll every 3 s)
        self.login_wait = None
        self.login_seen = False
        self.login_shift = 0.0
        self.duration_extra = 0.0
        self.sent_any = False

    def _new_usercmd(self, server_time):
        return {
            'serverTime': server_time,
            'angles[0]': 0,
            'angles[1]': angle_to_short(self.args.yaw),
            'angles[2]': 0,
            'forwardmove': self.args.forwardmove,
            'rightmove': 0,
            'upmove': self.args.upmove,
            'buttons': 0,
            'weapon': 0,
        }

    def _parse_commands(self, raw):
        parsed = []
        now = 0.0
        for item in raw:
            delay = 0.5
            text = item
            match = re.match(r'^([0-9]+(?:\.[0-9]+)?):(.*)$', item, re.S)
            if match:
                delay = float(match.group(1))
                text = match.group(2)
            now += delay
            parsed.append((now, text))
        return parsed

    # -- output ---------------------------------------------------------

    def log(self, message):
        stamp = time.monotonic() - self.start_time
        sys.stdout.write('[%7.3f] %s\n' % (stamp, message))
        sys.stdout.flush()

    def debug(self, message):
        if self.args.verbose:
            self.log(message)

    def check_exit(self, text):
        if self.exit_regex is None or self.exit_code is not None or self.exit_at is not None:
            return
        if self.exit_regex.search(text):
            self.log('exit-on matched: %s' % text)
            if self.args.cmd_on_exit:
                # the delays are relative to the moment the trigger matched
                base = time.monotonic() - self.active_time
                for delay, command in self._parse_commands(self.args.cmd_on_exit):
                    self.log('exit-on command %r in %.1fs' % (command, delay))
                    self.commands.append((base + delay, command))
                self.commands.sort()
            if self.args.exit_delay > 0:
                self.exit_at = time.monotonic() + self.args.exit_delay
                self.log('staying connected for %.1fs' % self.args.exit_delay)
            else:
                self.exit_code = 0

    # -- out of band ----------------------------------------------------

    def send_oob(self, text):
        self.sock.sendto(b'\xff\xff\xff\xff' + text.encode('latin-1'), self.address)

    def send_oob_compressed(self, text):
        payload = b'\xff\xff\xff\xff' + text.encode('latin-1')
        # NET_OutOfBandCompress compresses everything after "connect "
        header = payload[:12]
        body = payload[12:]
        self.sock.sendto(header + huff_compress(body), self.address)

    # -- netchan --------------------------------------------------------

    def send_payload(self, payload, message_ack, reliable_ack):
        """CL_Netchan_Encode + Netchan_Transmit for the compat stream."""
        if len(payload) > 12:
            key = (self.challenge ^ self.server_id ^ message_ack) & 0xFF
            string = self.server_commands[reliable_ack & MAX_RELIABLE_MASK]
            index = 0
            for i in range(12, len(payload)):
                if index >= len(string) or string[index] == '\0':
                    index = 0
                code = ord(string[index]) if string else 0
                if code > 127 or code == 0x25:
                    key ^= 0x2E << (i & 1)
                else:
                    key ^= code << (i & 1)
                key &= 0xFF
                index += 1
                payload[i] ^= key
        packet = struct.pack('<i', self.outgoing_sequence)
        packet += struct.pack('<H', self.qport)
        packet += bytes(payload)
        self.outgoing_sequence += 1
        self.sock.sendto(packet, self.address)

    def decode_packet(self, packet):
        """CL_Netchan_Decode: the compat stream XOR after the first 8 bytes."""
        # the first payload long is the server's acknowledge of our client
        # commands, it indexes the command string that keys the XOR stream
        reliable_ack = BitReader(packet, 32).read_long()
        data = bytearray(packet)
        key = (self.challenge ^ self.incoming_sequence) & 0xFF
        string = self.reliable_commands[reliable_ack & MAX_RELIABLE_MASK]
        index = 0
        for i in range(8, len(data)):
            if index >= len(string) or string[index] == '\0':
                index = 0
            code = ord(string[index]) if string else 0
            if code > 127 or code == 0x25:
                key ^= 0x2E << (i & 1)
            else:
                key ^= code << (i & 1)
            key &= 0xFF
            index += 1
            data[i] ^= key
        return data

    def handle_packet(self, packet):
        if len(packet) < 4:
            return
        if packet[:4] == b'\xff\xff\xff\xff':
            self.handle_oob(packet[4:].decode('latin-1', 'replace'))
            return
        if self.state in ('challenge', 'connecting'):
            return
        sequence = struct.unpack('<I', packet[:4])[0]
        fragmented = bool(sequence & FRAGMENT_BIT)
        sequence &= ~FRAGMENT_BIT
        offset = 4
        if fragmented:
            start, length = struct.unpack('<HH', packet[4:8])
            offset = 8
            if sequence != self.fragment_seq:
                self.fragment_seq = sequence
                self.fragment_buffer = bytearray()
            if start != len(self.fragment_buffer):
                self.debug('dropped fragment %d at %d' % (sequence, start))
                return
            self.fragment_buffer += packet[offset:offset + length]
            if length == FRAGMENT_SIZE:
                return
            self.debug('reassembled %d bytes from fragments' % len(self.fragment_buffer))
            packet = (struct.pack('<i', sequence) + bytes(self.fragment_buffer))
            self.fragment_buffer = bytearray()
        if sequence <= self.incoming_sequence:
            self.debug('out of order packet %d at %d' % (sequence, self.incoming_sequence))
            return
        self.incoming_sequence = sequence
        self.parse_server_message(self.decode_packet(packet), sequence)

    def handle_oob(self, text):
        line = ' '.join(text.split())
        self.log('oob: %s' % line)
        self.check_exit(line)
        tokens = line.split()
        if not tokens:
            return
        if tokens[0] == 'challengeResponse' and self.state == 'challenge':
            self.challenge = int(tokens[1])
            self.state = 'connecting'
            self.connect_time = 0.0
            self.log('challenge %d' % self.challenge)
        elif tokens[0] == 'connectResponse' and self.state == 'connecting':
            self.state = 'connected'
            self.log('connectResponse %s' % ' '.join(tokens[1:]))
            self.send_command_packet()

    # -- client packets -------------------------------------------------

    def add_reliable_command(self, text):
        self.reliable_seq += 1
        index = self.reliable_seq & MAX_RELIABLE_MASK
        self.reliable_commands[index] = sanitize_command(text)
        self.log('client command %d: %s' % (self.reliable_seq, text))

    def send_command_packet(self):
        writer = BitWriter()
        writer.write_long(self.server_id)
        writer.write_long(self.server_message_seq)
        writer.write_long(self.server_command_seq)
        for i in range(self.reliable_seq - self.reliable_ack):
            index = self.reliable_ack + 1 + i
            writer.write_byte(CLC_CLIENT_COMMAND)
            writer.write_long(index)
            writer.write_string(self.reliable_commands[index & MAX_RELIABLE_MASK])

        if self.usercmd_server_time > 0:
            key = self.checksum_feed ^ self.server_message_seq
            key ^= msg_hash_key(self.server_commands[self.server_command_seq & MAX_RELIABLE_MASK], 32)
            writer.write_byte(CLC_MOVE)
            writer.write_byte(1)
            # every packet deltas its first usercmd from the null command
            self.usercmd = self._new_usercmd(self.usercmd_server_time)
            write_delta_usercmd(writer, key, NULL_USERCMD, self.usercmd)

        writer.write_byte(CLC_EOF)
        self.send_payload(writer.data, self.server_message_seq, self.server_command_seq)

    # -- server message parsing -----------------------------------------

    def parse_server_message(self, packet, sequence):
        self.server_message_seq = sequence
        reader = BitReader(packet, 32)
        reliable_ack = reader.read_long()
        if reliable_ack > self.reliable_ack:
            self.reliable_ack = reliable_ack
        while True:
            command = reader.read_byte()
            if command == SVC_EOF:
                break
            if command == SVC_NOP:
                continue
            if command == SVC_SERVER_COMMAND:
                self.parse_command(reader)
            elif command == SVC_GAMESTATE:
                self.parse_gamestate(reader)
            elif command == SVC_SNAPSHOT:
                self.parse_snapshot(reader, sequence)
                # packet entities follow, they are not needed here and the
                # snapshot is the last element of a server message
                return
            elif command == SVC_DOWNLOAD:
                self.parse_download(reader)
            else:
                raise MsgError('illegible server message command %d' % command)

    def parse_command(self, reader):
        seq = reader.read_long()
        text = reader.read_string()
        if self.server_command_seq - seq >= 0:
            return
        self.server_command_seq = seq
        self.server_commands[seq & MAX_RELIABLE_MASK] = text
        self.log('seq %d: %s' % (seq, text))
        if 'you are now logged in as' in text or 'Login denied' in text:
            self.login_seen = True
        self.check_exit(text)

    def parse_gamestate(self, reader):
        self.server_command_seq = reader.read_long()
        configstrings = {}
        while True:
            command = reader.read_byte()
            if command == SVC_EOF:
                break
            if command == SVC_CONFIGSTRING:
                index = reader.read_short()
                if index < 0 or index >= MAX_CONFIGSTRINGS:
                    raise MsgError('configstring index %d out of range' % index)
                configstrings[index] = reader.read_string(1 << 15)
            elif command == SVC_BASELINE:
                reader.read_bits(GENTITYNUM_BITS)  # entity number
                read_delta_entity(reader, None)
            else:
                raise MsgError('bad gamestate command byte %d' % command)
        self.client_num = reader.read_long()
        self.checksum_feed = reader.read_long()

        system_info = configstrings.get(CS_SYSTEMINFO, '')
        server_info = configstrings.get(CS_SERVERINFO, '')
        self.server_id = int(info_value(system_info, 'sv_serverid') or 0)
        self.log('gamestate: %d configstrings, clientNum %d, serverId %d, '
                 'checksumFeed %d, map %s'
                 % (len(configstrings), self.client_num, self.server_id,
                    self.checksum_feed, info_value(server_info, 'mapname')))
        self.state = 'gamestate'
        # a gamestate always marks a server command sequence and the first
        # snapshot time base
        self.snapshot_wall = time.monotonic()
        self.snapshot_time = 0
        self.add_reliable_command('begin')

    def parse_snapshot(self, reader, sequence):
        server_time = reader.read_long()
        delta_num = reader.read_byte()
        reader.read_byte()  # snapFlags
        area_bytes = reader.read_byte()
        reader.read_data(area_bytes)
        base = None
        if delta_num:
            base = self.snapshots.get((sequence - delta_num) & PACKET_MASK)
        state = read_delta_playerstate(reader, base)
        self.snapshots[sequence & PACKET_MASK] = state
        self.snapshot_time = server_time
        self.snapshot_wall = time.monotonic()
        self.snapshot_count += 1

        if self.state == 'gamestate':
            # the gamestate is acknowledged by the next packet, from now on we
            # are playing and the usercmd serverTime follows the server clock
            self.state = 'active'
            self.active_time = time.monotonic()
            self.log('first snapshot: serverTime %d' % server_time)
        if self.args.log_origin:
            # stats[2] is STAT_WEAPONS (the defrag QVM is built without
            # MISSIONPACK, so STAT_WEAPONS is 2) and ammo[5] is
            # WP_ROCKET_LAUNCHER; both show the effect of give/strip
            self.log('snap %d: serverTime %d origin (%.1f %.1f %.1f) velocity '
                     '(%.1f %.1f %.1f) viewyaw %.1f clientNum %d pm_type %s '
                     'weapons %d ammo5 %d'
                     % (sequence, server_time,
                        state.get('origin[0]', 0.0), state.get('origin[1]', 0.0),
                        state.get('origin[2]', 0.0),
                        state.get('velocity[0]', 0.0), state.get('velocity[1]', 0.0),
                        state.get('velocity[2]', 0.0),
                        state.get('viewangles[1]', 0.0),
                        state.get('clientNum', -1), state.get('pm_type', 0),
                        state.get('stats[2]', 0), state.get('ammo[5]', 0)))

    def parse_download(self, reader):
        size = reader.read_short()
        if size <= 0:
            self.log('download: %s' % reader.read_string())
        else:
            reader.read_data(size)
            self.debug('download block of %d bytes' % size)

    # -- main loop ------------------------------------------------------

    def tick(self, now):
        if self.state == 'challenge':
            if now - self.connect_time >= CONNECT_RETRY:
                self.connect_time = now
                self.send_oob('getchallenge')
        elif self.state == 'connecting':
            if now - self.connect_time >= CONNECT_RETRY:
                self.connect_time = now
                info = '\\name\\%s\\protocol\\%d\\qport\\%d\\challenge\\%d' \
                       '\\rate\\%d\\snaps\\%d\\cl_guid\\RSBOT' % (
                           self.args.name, PROTOCOL, self.qport, self.challenge,
                           self.args.rate, self.args.snaps)
                self.send_oob_compressed('connect "%s"' % info)
                self.debug('sent connect packet')

        if self.state not in ('gamestate', 'active'):
            return

        # usercmd serverTime follows the last snapshot server time
        if self.snapshot_time:
            elapsed = int((now - self.snapshot_wall) * 1000.0)
            self.usercmd_server_time = self.snapshot_time + elapsed
        self.send_command_packet()

        if self.state == 'active':
            elapsed = now - self.active_time
            if self.login_wait is not None and (self.login_seen or elapsed > self.login_wait[1]):
                self.login_shift += elapsed - self.login_wait[0]
                self.login_wait = None
            while self.login_wait is None and self.commands \
                    and self.commands[0][0] <= elapsed - self.login_shift:
                scheduled, command = self.commands.pop(0)
                self.add_reliable_command(command)
                self.send_command_packet()
                if self.args.wait_login and command.strip() == 'say "!login"':
                    if not self.sent_any:
                        # a login that was put back to keep its distance from the login of
                        # another client (the per ip limit of the device login) does not use
                        # up the play time of this client
                        self.duration_extra += max(0.0, scheduled - 0.5)
                    self.login_wait = (elapsed, elapsed + 20.0)
                    self.login_seen = False
                self.sent_any = True

    def request_exit(self):
        """Leave the game on SIGTERM.

        The "disconnect" client command makes the server drop this client in
        the next frame, whereas a socket that just vanishes keeps its slot
        occupied until sv_timeout; the end-to-end scripts save those seconds
        on every stopped fake client.
        """
        if self.exit_code is not None or self.disconnect_sent:
            return
        self.disconnect_sent = True
        if self.state in ('active', 'gamestate', 'connected'):
            try:
                self.add_reliable_command('disconnect')
                self.send_command_packet()
            except (OSError, MsgError):
                pass
        self.exit_code = 0

    def run(self):
        self.log('client %s qport %d -> %s:%d (name %s, yaw %s)'
                 % (sys.argv[0], self.qport, self.address[0], self.address[1],
                    self.args.name, self.args.yaw))
        deadline = self.start_time + self.args.timeout
        next_send = 0.0
        while self.exit_code is None:
            now = time.monotonic()
            if self.exit_at is not None and now >= self.exit_at:
                self.exit_code = 0
                break
            if now >= deadline:
                self.log('timeout after %.1fs' % (now - self.start_time))
                self.exit_code = 1
                break
            if self.args.duration and self.state == 'active' \
                    and now - self.active_time - self.login_shift - self.duration_extra > self.args.duration:
                self.log('duration reached after %d snapshots' % self.snapshot_count)
                self.exit_code = 0
                break
            wait = min(deadline, next_send) - now
            try:
                readable, _, _ = select.select([self.sock], [], [], max(0.0, min(wait, 0.05)))
            except InterruptedError:
                continue
            if readable:
                try:
                    packet, _ = self.sock.recvfrom(65535)
                except OSError:
                    continue
                try:
                    self.handle_packet(packet)
                except MsgError as error:
                    self.log('protocol error: %s' % error)
                    self.exit_code = 2
                    break
            now = time.monotonic()
            if now >= next_send:
                self.tick(now)
                next_send = now + USERCMD_INTERVAL
        self.sock.close()
        return self.exit_code


def main(argv=None):
    parser = argparse.ArgumentParser(
        description='Minimal headless Quake 3 client for recordsystem e2e tests')
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=27960)
    parser.add_argument('--name', default='rs_bot')
    parser.add_argument('--yaw', type=float, default=0.0,
                        help='view yaw in degrees, the client runs straight forward')
    parser.add_argument('--duration', type=float, default=20.0,
                        help='seconds to play after the first snapshot (0 = forever)')
    parser.add_argument('--timeout', type=float, default=60.0,
                        help='hard wall clock limit in seconds')
    parser.add_argument('--cmd', action='append', default=[], metavar='[DELAY:]CMD',
                        help='reliable client command sent after entering the game, '
                             'optional DELAY seconds prefix (default 0.5), repeatable')
    parser.add_argument('--wait-login', action='store_true',
                        help='hold the commands after a plain "!login" until the server says '
                             'the player is logged in (max 20 s); the duration counts without '
                             'that wait')
    parser.add_argument('--exit-on', metavar='REGEX',
                        help='exit 0 when a server text matches this regular expression')
    parser.add_argument('--cmd-on-exit', action='append', default=[], metavar='[DELAY:]CMD',
                        help='reliable client command sent when --exit-on matched, '
                             'optional DELAY seconds prefix relative to the match '
                             '(default 0.5), repeatable')
    parser.add_argument('--exit-delay', type=float, default=0.0, metavar='SECONDS',
                        help='stay connected this long after --exit-on matched, '
                             'so the server can finish a job for this client')
    parser.add_argument('--rate', type=int, default=25000)
    parser.add_argument('--snaps', type=int, default=40)
    parser.add_argument('--log-origin', action='store_true',
                        help='print the playerstate origin/velocity of every snapshot')
    parser.add_argument('--forwardmove', type=int, default=127,
                        help='forwardmove of every usercmd, -128 is the anticheat '
                             'cheat value the engine already clamps while decoding')
    parser.add_argument('--upmove', type=int, default=0,
                        help='upmove of every usercmd, 10 is a jump script vector '
                             'and 64 the legitimate vector of a walking jump')
    parser.add_argument('--verbose', action='store_true')
    args = parser.parse_args(argv)

    client = Q3Client(args)
    signal.signal(signal.SIGTERM, lambda *_: client.request_exit())
    try:
        return client.run()
    except KeyboardInterrupt:
        return 130


if __name__ == '__main__':
    sys.exit(main())
