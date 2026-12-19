# Two-screen setup wizard previews

Captured from the actual CPU-only setup wizard via a PTY. Supported hardware and temperature readings are synthetic. ANSI color has been stripped; the ASCII cases use NO_COLOR and LANG=C.

## 1. Connection, 80 × 24, empty fields

```text
  TST Swap Miner  1 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Connect to your pool

  Use a public wallet address or pool login.

  › Pool address    ▕ ▌pool.example:3333                                   ▏
    Wallet / login  ▕ Public wallet address or pool login                  ▏

    Continue

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## 1. Connection, 80 × 24, required fields entered

```text
  TST Swap Miner  1 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Connect to your pool

  Use a public wallet address or pool login.

    Pool address    ▕ pool.example:3333                                    ▏
    Wallet / login  ▕ PUBLIC-WALLET                                        ▏

  › [ Continue ]

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## 2. Finish, 80 × 24, supported synthetic GPU

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Ready to save

  Mining runs in this terminal. Ctrl-C stops it.

  Hardware  Synthetic RTX Sentinel - automatic settings
  Guardian  On - GPU 80 C, hotspot 95 C, memory 95 C

  › [ Save and start mining ]
    Save and exit
    Customize settings
    Back

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## 1. Connection, 40 × 24, ASCII fallback

```text
  TST Swap Miner  1 OF 2
 ---------------------------------------

  Connect to your pool

  Use a public wallet address or pool
  login.

  > Pool address
    [ _pool.example:3333             ]
    Wallet / login
    [ Public wallet address or p...  ]

    Continue

 ---------------------------------------
  Tab / arrows move  -  Enter select  -
  Esc cancel
```

## 2. Finish, 40 × 24, unavailable GPU

```text
  TST Swap Miner  2 OF 2
 ---------------------------------------

  Ready to save

  Save your settings for later.

   Hardware: Mining unavailable - check
   GPU or settings
   Guardian: Unavailable - no
   temperature sensors

    Save and start mining
    (unavailable)
  > [ Save and exit ]
    Customize settings
    Back

 ---------------------------------------
  Tab / arrows move  -  Enter select  -
  Esc cancel
```

## Optional monitoring, 40 × 24, unavailable Aurel

```text
  TST Swap Miner  CUSTOMIZE
 ---------------------------------------

  Additional monitoring

   Aurel adds optional temperature
   readings. Guardian works
   independently.
    Aurel
    (*) Disabled
    ( ) Enabled (unavailable)
    ( ) Install library (unavailable)
  > Local dashboard
    (*) Disabled
    ( ) Enabled
    Done

 ---------------------------------------
  Tab / arrows move  -  Space change  -
  Enter select  -  Esc cancel
```

## 1. Connection, 32 × 24, ASCII fallback

```text
  TST Swap Miner  1 OF 2
 -------------------------------

  Connect to your pool

  Use a public wallet address
  or pool login.

  > Pool address
    [ _pool.example:3333     ]
    Wallet / login
    [ Public wallet addr...  ]

    Continue

 -------------------------------
  Tab / arrows move  -  Enter
  select  -  Esc cancel
```

## 2. Finish, 32 × 24, unavailable GPU

```text
  TST Swap Miner  2 OF 2
 -------------------------------

  Ready to save

  Save your settings for later.

   Hardware: Mining unavailable
   - check GPU or settings
   Guardian: Unavailable - no
   temperature sensors

    Save and start mining
    (unavailable)
  > [ Save and exit ]
    Customize settings
    Back

 -------------------------------
  Tab / arrows move  -  Enter
  select  -  Esc cancel
```

## Optional monitoring, 32 × 24, unavailable Aurel

```text
  TST Swap Miner  CUSTOMIZE
 -------------------------------

  Additional monitoring

   Aurel adds optional
   temperature readings.
   Guardian works independently.
    Aurel
    (*) Disabled
    ( ) Enabled (unavailable)
    ( ) Install library
      (unavailable)
  > Local dashboard
    (*) Disabled
    ( ) Enabled
    Done

 -------------------------------
  Tab / arrows move  -  Space
  change  -  Enter select  -
  Esc cancel
```

## Optional customization menu, 80 × 24

```text
  TST Swap Miner  CUSTOMIZE
 ───────────────────────────────────────────────────────────────────────────────

  Customize settings

  › [ Pool and worker ]
    Hardware and Guardian
    Additional monitoring
    Display and statistics
    Profile and file

    Done

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Space change  ·  Enter select  ·  Esc cancel
```

## Existing Guardian conflict (core-only, repair), 80 × 24

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Ready to save

  Resolve protection settings before saving.

  Hardware  Synthetic RTX Sentinel - automatic settings
  Guardian  Needs attention - configured sensors unavailable

    Save and start mining (unavailable)
    Save and exit (unavailable)
  › [ Customize settings ]
    Back

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## Optional Guardian resolution, 80 × 24

```text
  TST Swap Miner  CUSTOMIZE
 ───────────────────────────────────────────────────────────────────────────────

  Hardware and Guardian

    Memory layout  ◉ Automatic (recommended)   ○ 12G   ○ 8G
    Guardian       ○ Disabled   ○ Enabled (unavailable)
  Protection     Needs attention - configured sensors unavailable
  Hotspot limit  88 C (NVML unavailable; mining blocked)
  Memory limit   89 C (NVML unavailable; mining blocked)
  › [ Use supported temperature limits ]
    Keep protection and save only
    Done

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Space change  ·  Enter select  ·  Esc cancel
```

## Existing Guardian conflict (none, disable), 80 × 24

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Ready to save

  Resolve protection settings before saving.

  Hardware  Synthetic RTX Sentinel - automatic settings
  Guardian  Needs attention - configured sensors unavailable

    Save and start mining (unavailable)
    Save and exit (unavailable)
  › [ Customize settings ]
    Back

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## Existing Guardian conflict (none, keep), 80 × 24

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Ready to save

  Resolve protection settings before saving.

  Hardware  Synthetic RTX Sentinel - automatic settings
  Guardian  Needs attention - configured sensors unavailable

    Save and start mining (unavailable)
    Save and exit (unavailable)
  › [ Customize settings ]
    Back

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## Explicitly retained protection, save-only, 80 × 24

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────────────────────────────────────────────────────

  Ready to save

  Restore temperature sensors before mining.

  Hardware  Synthetic RTX Sentinel - automatic settings
  Guardian  Existing protection kept - mining unavailable

    Save and start mining (unavailable)
  › [ Save and exit ]
    Customize settings
    Back

 ───────────────────────────────────────────────────────────────────────────────
  Tab / arrows move  ·  Enter select  ·  Esc cancel
```

## 2. Finish, 32 × 24, supported synthetic GPU

```text
  TST Swap Miner  2 OF 2
 ───────────────────────────────

  Ready to save

  Mining runs in this terminal.
  Ctrl-C stops it.

   Hardware: Synthetic RTX
   Sentinel - automatic settings
   Guardian: On - GPU 80 C,
   hotspot 95 C, memory 95 C

  › [ Save and start mining ]
    Save and exit
    Customize settings
    Back

 ───────────────────────────────
  Tab / arrows move  ·  Enter
  select  ·  Esc cancel
```

## Optional preferences, 32 × 24, scrolled to focused choice

```text
  TST Swap Miner  CUSTOMIZE
 ───────────────────────────────

  Display and statistics

   ... more above
    Electricity rate
    ▕ Optional cost per kWh  ▏
    Console
    ◉ Compact
    ○ Detailed
  › Notifications
    ◉ Off
    ○ Accepted shares
    ○ Shares and new jobs
    ○ New jobs
    Done

 ───────────────────────────────
  Tab / arrows move  ·  Space
  change  ·  Enter select  ·
  Esc cancel
```
