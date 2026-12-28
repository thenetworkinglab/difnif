# The IBM ESDI interface, and what a controller emulation has to do

This describes the disk interface of IBM's PS/2 ESDI controllers as the PS/2
sees it, and what a card that imitates one must do. It's written for someone
building a new controller from scratch, with IBM's manuals next to them. It
describes behaviour only, and assumes no knowledge of any existing
implementation.

It combines IBM's documents, two PS/2 BIOS ROMs, IBM's diagnostics and an OS/2
driver with what was seen while running an emulated DBA-ESDI drive (the DifNif)
in a PS/2 Model 55 SX and a Model 70.

Licence: CERN-OHL-S-2.0 OR GPL-2.0-or-later.

## How to read this

### What kind of statement each one is

| Tag | Meaning |
|---|---|
| **(a)** | Documented by IBM; the citation follows |
| **(b)** | Seen on a real PS/2; the machine and software follow |
| **(c)** | Worked out from code: the BIOS ROMs, a driver or the diagnostics |
| **(d)** | Assumed, inferred or untested |

A tag on a heading or table applies to everything under it unless something
there has its own. Advice ("so a controller must...") follows from the tagged
facts next to it. **Differs from IBM** marks places where real behaviour, or
what software needs, isn't what IBM's text says.

### IBM's documents

| Short name | Document |
|---|---|
| **DASD** | *IBM DASD Storage Interface Specification, Micro Channel*, Rev 2.2, PN 38F7631, September 1991 ([PDF](https://ardent-tool.com/docs/pdf/j_mcspec.pdf)). The DBA-ESDI drives, ID DF9F |
| **EA** | *ESDI Fixed Disk Drive Adapter/A Technical Reference*, 6280015, April 1987. The slot adapter, ID DDFF. Printed page numbers (PDF page minus 6) |
| **HI** | *PS/2 Hardware Interface Technical Reference*, May 1988, Micro Channel Architecture section |
| **BI** | *PS/2 and PC BIOS Interface Technical Reference*, May 1988 |
| **M55** | *PS/2 Model 55 SX Technical Reference*, February 1989 |
| **M70** | *PS/2 Model 70 Technical Reference*, May 1988 |

The Model 80 Technical Reference was searched too; nothing in it adds to these
for ESDI. BI covers INT 13h for fixed disks (pages 2-58 to 2-68) but says
nothing about how the BIOS talks to an ESDI controller.

### The code that was read

| Short name | What it is |
|---|---|
| **BIOS** | The INT 13h fixed disk driver and start-up test in the 55 SX ROM dated 11/02/88 and the Model 70 ROM dated 12/15/89. The ESDI logic is the same in both |
| **ABIOS** | The protected-mode disk driver in the same two ROMs. Also the same logic in both |
| **DIAG** | The ESDI test module on the Model 70 Reference Diskette |
| **OS2DRV** | OS/2 2.1's disk driver for PS/2 ESDI and ST-506 disks |

Other ROM versions may differ. **(d)**

### Words used here

- **Host**: the PS/2: its processor, DMA controller and software.
- **Block**: 512 bytes, 256 words. **RBA**: relative block address, from 0.
  (EA calls it a relative *byte* address, but it counts blocks.)
- **Status 0-7**: bits of the basic status register at 3512h.
- **ID** (of an interrupt): the low four bits of the interrupt status register.
- **EOI**: end of interrupt, an attention request (not the PS/2's own interrupt
  controller).
- First words of commands are given in hex as the host writes them: 4601h is
  "read, device 0".

### The ten things most likely to go wrong

If you read nothing else:

1. Busy must be set by the write to the attention register itself. The BIOS
   gives up at once if its next status read shows busy clear (section 3.3).
2. The interrupt status bit must be set even when the control register's
   interrupt enable is off (section 6).
3. DMA enable must clear itself at terminal count, or OS/2 hangs (section 5.5).
4. The reset that follows power-on must leave a waiting EAh interrupt that
   survives the PS/2 configuring the card (section 7.2).
5. A seek to device 1 must fail, or the BIOS counts a second drive
   (section 10.1).
6. POS register 3 bit 3 must read back as written, or the BIOS doesn't find the
   card (section 1.3).
7. The channel reset signal must reset everything, including POS (section 7.1).
8. The DMA request must be gone 30 ns after the last transfer (section 5.4).
9. Unread status must not leak into the next command (section 3.6).
10. A write's completion means the data is on the media (section 5.8).

## 1. The two controllers

### 1.1 What they are

| | DBA-ESDI drive | ESDI Fixed Disk Drive Adapter/A |
|---|---|---|
| ID | DF9F (a: DASD p17, Fig 8) | DDFF (a: EA p9) |
| Form | Drive with its controller, on a 72-pin or other direct connector | Card in a slot, two ESDI drives on cables (a: EA p1, p50) |
| Drives | One, device 0 (a: DASD p11, Fig 2) | Two, devices 0 and 1 (a: EA p13, Fig 13) |
| ROM on the card | No | Yes, 16 KB, can be switched off (a: EA p1, p11) |

In both machines the drive's own connector is **slot 4**, after the three Micro
Channel slots, and both configuration programs show it that way. (b: 55 SX and
Model 70) To put it in setup, write 0Bh to port 96h: bit 3 turns setup on, and bits
2-0 select the connector, counting from 0. (a: M55 p2-11 and p2-12)

IBM's two manuals number it differently. M55 p3-6 calls it "channel connector 3",
which is that select value; M70 p3-7 calls it connector 4, which is the slot number.
They mean the same place.

In the 55 SX, the three slots are on a riser card, with the adapters lying
horizontally. The drive's 72-pin connector is on the riser's top edge (a: M55 p3-6),
and a wide flat cable runs from there to the drive. (b: 55 SX)

The BIOS doesn't care which connector the controller is in: it searches the IDs of all
of them. **(c: BIOS)**

### 1.2 POS registers

POS registers answer only while `-CD SETUP` is active, and the normal registers
only while it isn't. (a: DASD p17, EA p9)

| POS | Bits | DF9F (a: DASD p17-20, Figs 8-11) | DDFF (a: EA p9-11, Figs 6-10) |
|---|---|---|---|
| 0 | 7-0 | 9Fh | FFh |
| 1 | 7-0 | DFh | DDh |
| 2 | 7 | Reserved | Reserved, always 0 |
| 2 | 6 | Fairness: **1 = on**, 0 = off | Fairness: **0 = on**, 1 = off |
| 2 | 5-2 | Arbitration level | Same |
| 2 | 1 | 0 = 3510-3517h, 1 = 3518-351Fh | Same |
| 2 | 0 | 1 = card enabled | Same |
| 3 | 7 | Reserved | Reserved, always 0 |
| 3 | 6 | DMA enable at terminal count: 0 = reset it, 1 = leave it | Reserved, always 0 |
| 3 | 5-4 | Pause between bursts: 00 no bursts, 01 16 us, 10 24 us, 11 30 us | Burst length: 00 no bursts, 01 8, 10 16, 11 24 words |
| 3 | 3 | Reserved | 1 = ROM off |
| 3 | 2-0 | Reserved | ROM address: C0000h plus 16 KB times this |
| 4 | 2-1 | Bus release after `-PREEMPT`: 00 at once, 01 after 3 us, 1x after 6 us | Not used, FFh |
| 4 | 0 | "Reserved" in Fig 11, but section 3.4.3 (p26) says it enables pacing | Not used |
| 5-7 | | Not supported; reported as FFh (DASD p62, Fig 63) | Not used, FFh |

Notes:

- **The fairness bit means opposite things on the two cards.** The general rule
  for Micro Channel masters matches DF9F: 1 means fairness is on, and that's the
  default (a: HI, POS section).
- On DDFF, POS 2 clears at power-on, and a channel reset clears the enable bit.
  (a: EA p10)
- **IBM contradicts itself about POS 4 bit 0** (table above). The Model 70
  leaves POS 4 at 00, so by section 3.4.3 pacing is off, even though its
  configuration program says "24 microseconds" (section 1.4).
- A disabled card ignores all normal reads and writes and never drives its
  interrupt line. (a: EA p10)

### 1.3 What the BIOS requires before it uses a controller (c: BIOS)

| Check | Needed |
|---|---|
| ID | DF9F or DDFF, in any connector |
| POS 2 bit 0 | 1 (enabled) |
| POS 2 bit 1 | 0 (primary address, 3510h) |
| POS 3 bit 3 | **1** |
| Setup memory (CMOS) byte 0Eh, bits 7, 6 and 1 | All 0 |

**Differs from IBM:** POS 3 bit 3 is "reserved" on DF9F, but the BIOS insists on
it being 1 there too. On DDFF it means "ROM off", which fits: the BIOS has its
own driver and wants the card's switched off. The configuration program's
description file sets it (section 1.4), so a card only has to store the bit and
give it back.

The BIOS ignores a controller at the alternate address. Only ABIOS looks there
(section 10.2).

### 1.4 What the PS/2 writes there

| Machine | POS 2 | POS 3 | POS 4 | Meaning |
|---|---|---|---|---|
| Model 70, configured (b: DOS) | 55h | 28h | 00h | Fairness on, level 5, primary, enabled; 24 us, bit 3 set, DMA enable resets at terminal count; release at once |

The 55 SX's register values weren't recorded, but its configuration program showed the
same settings: level 5, 24 us, fairness on, primary address. (b: 55 SX) With bit 3 of
POS 3 needed by the BIOS (section 1.3) and bit 6 left at 0 (section 5.5), that gives
the same 55h and 28h. (d) Before configuration, the card in these tests read 78h and
00h; that was its own power-on value, not something the PS/2 wrote.

The configuration program offers four choices for this controller: arbitration level,
burst pacing (off, 16, 24, 31 us), fairness, and port address. It has none for POS 4.
**(b: both machines; the list of pacing values is from the Model 70)** It says 31 us
where DASD says 30.

### 1.5 Every difference software can see

| | DF9F | DDFF |
|---|---|---|
| Fairness bit | 1 = on | 1 = off |
| POS 3 bits 5-4 | Pause between bursts | Length of a burst |
| DMA enable at terminal count | POS 3 bit 6 decides | EA p2 says the card disables it; p15 says "optionally" |
| Interrupt status bit 4 | 1 = controller failed its own tests (DASD p15) | Always 0 (EA p18) |
| Commands at once | One | One per drive plus one for the adapter: three (EA p14) |
| Command to a busy device | Not covered | Attention error (EA p14) |
| Command to a device that isn't there | Command error 13h exists (DASD p52, Fig 52) | "Invalid parameter" (EA p13); 13h also exists (EA p45) |
| Commands 10h, 11h, 12h, 14h | Documented (DASD p32) | Listed as "reserved" (EA p23, Fig 25) |
| Commands 1Ah, 1Bh, 1Ch | Documented | Not listed |
| Device status block | 3 words (DASD p57) | 9 words, with ESDI drive status (EA p36, Fig 37) |
| Controller configuration | Buffer size codes 30h and 36h (DASD p56) | A 32-bit revision, no buffer size (EA p39, Fig 40) |
| Drive configuration, word 1 bit 1 | Not used | 1 = removable media (EA p38) |
| ID in the POS report | 9Fh, DFh | FFh, DDh (EA p39) |
| Park | Next access unparks (DASD p39) | "Not ready" until power-off (EA p28) |
| Defect list | DASD says up to 254 blocks | EA says up to 126 |
| Extra command errors | None | 0Ch, 0Eh, 11h, FFh (EA p45) |
| Extra device errors | None | 08h, 0Ah, 0Ch, 16h, 17h, 81h-86h (EA p46) |
| Reset completion | After recalibration (DASD p22) | May come before the drives have recalibrated (EA p15) |
| Soft reset right after a good hard reset | Not covered | Skips the self test (EA p47) |

All **(a)**. On whether a real DDFF has the "reserved" commands: the BIOS sends
06F0h, 06F1h, 06F2h and 06E9h to whichever controller it finds, and fails the
start-up test if the buffer commands don't work, so a DDFF card must have them.
**(c: BIOS)** What it answers, and what buffer size it reports, isn't known;
the documented reply has no size code, which the BIOS would misread
(section 9.3). **(d)**

**Which to imitate:** DF9F. It's the better documented, needs no ROM and has one
drive. Everything marked (b) here was seen with DF9F; **DDFF has never been
tried.**

## 2. Host registers

### 2.1 Addresses

(a: DASD p10, Fig 1; EA p12, Fig 11)

| Primary | Alternate | Read | Write | Width |
|---|---|---|---|---|
| 3510h | 3518h | Status interface | Command interface | 16 bits |
| 3512h | 351Ah | Basic status | Basic control | 8 bits |
| 3513h | 351Bh | Interrupt status | Attention | 8 bits |
| 3514h | 351Ch | Data | Data | 16 bits |
| 3516h | 351Eh | Not defined | Not defined | |

- EA's list leaves out the data register, though EA p1 says programmed I/O is
  supported.
- The card must decode all 16 address lines, and **answer only at the address POS
  2 selects**. ABIOS writes to the other one while looking for a second controller
  (section 10.2), and a card that listens at both has its control register changed.
- The BIOS uses 16-bit accesses for 3510h and 8-bit ones for 3512h and 3513h.
  (c: BIOS)
- Nothing seen so far uses 8-bit accesses to 3510h, 16-bit accesses to 3512h, or
  the data register by programmed I/O. **(b, c)** What an IBM controller does
  with them is unknown. **(d)**

### 2.2 Attention (3513h, write)

(a: DASD p11-12, Figs 2-3; EA p13, Figs 12-14)

| Bits | Meaning |
|---|---|
| 7-5 | Device: 0 = drive, 1 = second drive (DDFF only), 7 = the controller |
| 4 | Reserved, 0 |
| 3-0 | 1 command, 2 EOI, 3 abort, 4 reset (device must be 7) |

Writing it sets busy at once (DASD p11). The host must first see busy and
interrupt pending both clear, with its interrupts disabled (DASD p11, p23).

### 2.3 Basic control (3512h, write)

(a: DASD p13, Fig 4; EA p15, Fig 15)

| Bit | Meaning |
|---|---|
| 7 | Reset the controller. POS isn't affected |
| 6-2 | Reserved, 0 |
| 1 | DMA enable |
| 0 | Interrupt enable |

Reset value 00h (d, consistent with b: both machines boot with it). Channel
reset must clear it (section 7.1).

### 2.4 Basic status (3512h, read)

(a: DASD p14, Fig 5; EA p16-17, Fig 16)

| Bit | Name | Set when | Cleared when |
|---|---|---|---|
| 7 | DMA enabled | The host sets control bit 1 | The host clears it, or terminal count does |
| 6 | Interrupt pending | An interrupt is about to be presented | The interrupt is serviced |
| 5 | Command in progress | The last command word arrives | The host sends EOI |
| 4 | Busy | The host writes attention | The command block is in, or an EOI, abort or reset is done |
| 3 | Status full | The controller loads a status word | The host reads 3510h |
| 2 | Command full | The host writes 3510h | The controller has taken the word |
| 1 | Transfer request | The controller is ready to move data | Not stated |
| 0 | Interrupt | An interrupt is presented | The host reads 3513h |

What IBM's text leaves open, and what works:

- **Bits 2, 3, 4 and 7 must change within the bus cycle that causes it.** The
  host's very next cycle can be a status read. They can't wait for a processor
  to notice.
- **Bit 7 must follow control bit 1 immediately.** ABIOS writes it and reads it
  back to find a second controller. (c: ABIOS)
- **Bit 0 ignores the interrupt enable.** The BIOS and ABIOS both poll it with
  interrupts disabled on the card. (c: BIOS, ABIOS)
- **Bits 6 and 0 can rise and fall together**, both cleared by reading 3513h.
  (b: 55 SX and Model 70, DOS and OS/2 1.1) They can't be left until EOI for
  data-ready and attention error, which get none, because ABIOS won't start a
  command while bit 6 is set. (c: ABIOS)
- A status read must return one consistent moment. Take the value when the read
  starts and hold it (section 11, bug 7).

### 2.5 Interrupt status (3513h, read)

(a: DASD p15-16, Figs 6-7; EA p18, Figs 18-19)

Bits 7-5 are the device, bit 4 means the controller failed its own tests (DF9F
only), and bits 3-0 are the ID:

| ID | Meaning | Status block | Host sends EOI |
|---|---|---|---|
| 1 | Success | Yes | Yes |
| 3 | Success, ECC used | Yes | Yes |
| 5 | Success after retries | Yes | Yes |
| 6 | Format partly done | One word | Not needed (section 3.7) |
| 7 | Success, ECC and retries | Yes | Yes |
| 8 | Done, with a warning | Yes | Yes |
| 9 | Abort done | Yes | Yes |
| A | Reset done | One word | Yes |
| B | Ready to transfer data | **None** | **No** (DASD p25) |
| C | Command failed (see device error) | Yes | Yes |
| D | DMA error; repeat the whole command | Yes | Yes |
| E | Command block error (see command error) | Yes | Yes |
| F | Attention error | **None** | **No** (DASD p25) |

0, 2 and 4 are reserved.

Reading it clears the interrupt (DASD p15). **The value must stay readable
afterwards**, because on a timeout the BIOS reads it with nothing pending.
(c: BIOS)

The device number matters: the BIOS echoes bits 7-5 in its EOI (c: BIOS), and
ABIOS checks them against the device it's waiting for (c: ABIOS). A command to
device 7 must finish with E1h, not 01h.

### 2.6 Status interface (3510h, read)

One word at a time. Status bit 3 says a word is there; reading takes it.
(a: DASD p25) The controller then loads the next and sets bit 3 again.

### 2.7 Accesses at the wrong moment

IBM covers few of these. "Sensible" is a recommendation. **(d)** unless tagged.

| Access | Who does it | Sensible behaviour |
|---|---|---|
| EOI when no interrupt is waiting for one | BIOS, after a command times out (c) | Accept it, clear busy, change nothing else |
| EOI while busy is set | Every reset (a: DASD p23) | Accept it; this is what clears busy |
| Interrupt status read, nothing pending | BIOS, after a timeout (c) | Return the last value |
| Status interface read, nothing there | BIOS, once after a failed reset (c) | Return anything; don't stall the bus; don't lose the next word |
| Command to a device already busy | Nobody seen | Attention error (a: EA p14, for DDFF) |
| Invalid attention code, or bit 4 set | Nobody seen | Attention error (a: DASD p23) |
| Reset at any time | BIOS, ABIOS (c) | Always accept |
| Command word when none is expected | Nobody seen | Discard it and clear status bit 2, or it stays set for ever |
| Data register with no transfer request | Nobody seen | Finish the cycle; never hold the bus |
| DMA enabled with no transfer waiting | ABIOS, looking for a second controller (c) | Don't request the bus |
| Anything while the card is disabled | Nobody seen | Don't answer (a: EA p10) |
| Anything at the address not selected | ABIOS (c) | Don't answer |

## 3. The command protocol

### 3.1 One command, start to finish

(a: DASD p20-26; EA p6-8, Figs 4-5; order confirmed b: both machines, DOS)

| Step | Who | What | Status bits after |
|---|---|---|---|
| 1 | Host | Checks busy and pending are clear | |
| 2 | Host | Writes attention: device and code 1 | Busy set |
| 3 | Host | Writes a command word | Command full set |
| 4 | Card | Takes it | Command full clear |
| 5 | Both | Repeat 3-4 for each word: 2 or 4 | |
| 6 | Card | Has the last word | In progress set, **then** busy clear |
| 7 | Card | If data is to move: interrupt, ID B | Interrupt set |
| 8 | Host | Reads interrupt status; no EOI | Interrupt clear |
| 9 | Both | Data moves (section 5) | |
| 10 | Card | Loads status word 0, interrupts with the result | Status full, interrupt set |
| 11 | Host | Reads interrupt status | Interrupt clear |
| 12 | Host | Reads the status block, or doesn't | |
| 13 | Host | Writes attention: device and code 2 (EOI) | Busy set |
| 14 | Card | Drops unread status, clears in progress | Busy clear |

### 3.2 Order that matters

- **Step 6:** set "in progress" before clearing busy. Otherwise the host can see a
  card that's neither busy nor working. **(d)**
- **Step 10:** load the status word before raising the interrupt. IBM says the host
  polls for it (a: DASD p25), and the BIOS and ABIOS do, but for ID 6 the BIOS
  reads it without looking (c: BIOS, section 3.7).
- **Step 14:** finish everything belonging to the old command before clearing busy.
  The host can write the next attention in its next bus cycle, and its first
  command word in the one after. An implementation that empties the command
  interface *after* clearing busy loses that word. (Seen in simulation only)
- The controller shouldn't present a new interrupt until the last one has had its
  EOI (a: EA p14). Data-ready and the periodic format interrupts are the
  exceptions, since they get none.

### 3.3 The command block

(a: DASD p29-32, Figs 18-23)

Word 0:

| Bits | Meaning |
|---|---|
| 15-14 | Length: 00 = 2 words, 01 = 4 words; others reserved |
| 13-10 | Options. Bit 10 is "cache bypass" and the others are reserved; IBM doesn't check any of them (DASD p30). Two commands use bit 11 (sections 4.11 and 9.2) |
| 9-8 | Must be 10; IBM rejects the command otherwise (DASD p30) |
| 7-5 | Device |
| 4-0 | Command code |

- **Compare only the bits that mean something.** IBM's figures print read and write
  as 42xxh (DASD p42, p48), but the BIOS sends 46xxh (b, c). Both must work.
- Take the number of words from bits 15-14, not from the command code.
- For a block with a wrong bit 9 or 8, a reserved length or an unknown code, answer
  "command block error" (ID E) with a command error. IBM says such a block is
  rejected (DASD p30) but not when; a reserved length can only sensibly be
  treated as 2 words. **(d)**

How the BIOS sends it (c: BIOS):

1. Writes 01h to control: interrupts on, DMA off.
2. Waits up to about 1 s for busy to clear. **Differs from IBM**, which says the
   BIOS waits 4 s (EA p6). It doesn't check interrupt pending.
3. Writes attention.
4. For each word: reads status. **If busy is clear, it gives up immediately.** If
   command full is set, it waits, up to about 1 s. Then it writes the word.

Step 4 is why busy must be set by the attention write itself, and must stay set
until the *last* word has arrived.

ABIOS waits for busy set and command full clear before each word. It reads status up
to 65,536 times, pauses for about 0.2 ms, and tries once more. (c: ABIOS) That's a
count of reads, not a time: roughly 0.1 s a try, less on a faster processor. (d)

### 3.4 Status blocks

Word 0 is always: length in the high byte, device in bits 7-5, command code in
bits 4-0. (a: DASD p50)

**Differs from IBM:** EA p20 says the length is the number of words *to follow*.
It isn't: it includes word 0. IBM's own figures show that (a 7-word block says
07h, DASD p50), and so does the BIOS, which reads that many in all. (c: BIOS)
The BIOS rejects a length above 9; ABIOS doesn't read a block of more than 7.
(c)

The normal "command complete" block (a: DASD p50-54, Figs 50-54):

| Word | High byte | Low byte |
|---|---|---|
| 0 | 07h | Device and command |
| 1 | Command status: same codes as the interrupt ID | Command error |
| 2 | Device status bits | Device error |
| 3 | Blocks not done | |
| 4, 5 | Last RBA processed, low word first | |
| 6 | Blocks that needed recovery | |

For seek and park, words 3 and 6 are 0. (a: EA p47)

**Command errors** (word 1, low byte; a: DASD p52, Fig 52; EA p45):

| Code | Meaning | | Code | Meaning |
|---|---|---|---|---|
| 00 | None | | 0B | Format warning: secondary map full |
| 01 | Bad parameter | | 0D | Format: checksum of the host's list is wrong |
| 03 | Command not supported | | 0F, 10 | Format warnings: push table, too many pushes |
| 04 | Aborted | | 12 | Format warning: errors while verifying |
| 06 | Rejected, controller failed its tests | | 13 | Invalid device for this command |
| 07 | Format without format prepare | | 0C, 0E, 11, FF | DDFF only |
| 08, 09, 0A | Format: primary map, secondary map, self test | | others | Reserved |

**Device status** (word 2, high byte; a: DASD p53, Fig 53):

| Bit | Meaning | | Bit | Meaning |
|---|---|---|---|---|
| 8 | Seek or command complete | | 11 | Selected |
| 9 | At track 0 | | 12 | Ready |
| 10 | Write fault | | 14 | Standby (DF9F only) |

**Device errors** (word 2, low byte; a: DASD p54, Fig 54):

| Code | Meaning | | Code | Meaning |
|---|---|---|---|---|
| 00 | None | | 0D | Write fault |
| 01 | Seek fault | | 0E | Read fault |
| 02 | Interface fault | | 0F | No index or sector pulse |
| 03, 04 | Block not found | | 10 | Not ready |
| 05 | Data ECC error | | 11 | Seek error |
| 06 | ID CRC error | | 12 | Bad format |
| 07 | **RBA out of range** | | 13 | Volume overflow |
| 09 | Defective block | | 14, 15, 18 | Address marks or IDs not found |
| 0B | Selection error | | | |

For an emulation on flash storage these are enough **(d)**: ID C with device
error 07h for a bad address, 05h for a block that can't be read, 0Dh for one that
can't be written, and 10h for no media.

**Clear the error codes at the start of each command.** An error left over from an
earlier one was reported inside later, successful blocks (bug 15).

### 3.5 What the host reads, and when

| Software | After success | After anything else |
|---|---|---|
| BIOS (c; b: DOS, both machines) | EOI at once. **The status block isn't read** | Reads the block, then EOI |
| BIOS, information commands (c) | Reads the block, then EOI | The same |
| ABIOS (c; b: OS/2 1.1) | EOI at once, block not read | Reads the block, then EOI |

If the BIOS gets a result that should have a block and the block doesn't come, it
waits about 1 s for each word, then treats the command as failed **and sends no
EOI**. (c: BIOS)

The BIOS treats an attention error (ID F) the same way: it waits a second for a
block that IBM says doesn't exist. ABIOS knows there's none, and sends no EOI.
(c) So after an attention error the controller must return to idle by itself. IBM
doesn't say when busy clears; the safe choice is to clear it before raising the
interrupt. **(d)**

### 3.6 Status that isn't read

- The host may skip some or all of the block and go to EOI. (a: DASD p25,
  EA p14)
- The controller must then withdraw the word it has on offer. If "status full" is
  still set when the next command starts, the next reader takes a stale word.
  (d; no IBM controller was checked)
- IBM's controllers keep the last block for each device until its next command or
  status request, and command 07h asks for it again. (a: DASD p25, p36)

**The reset status word may be an exception.** DASD p25 and EA p20 say the status
interface holds the reset information after a reset. ABIOS reads that word
*after* sending the EOI, and doesn't count a second controller that has none.
(c: ABIOS, section 10.2) But the BIOS sends the same EOI without ever reading the
word, and its next command must not find it there. Both are satisfied by this:

> After a reset, keep the reset status word on offer through the EOI, and drop it
> when the next command request is written to attention.

That hasn't been tried. **(d)** What has been running, dropping it at the EOI
like any other status, works with DOS and OS/2 1.1 at the primary address. **(b)**

### 3.7 Periodic interrupts during a format

If the host asks for them, the controller interrupts with ID 6 after each
cylinder and offers one status word: 1 for surface analysis, 2 for formatting. It
goes on once that word has been read. (a: DASD p35, EA p31)

The BIOS reads the word straight away without checking that it's there, sends
**no EOI**, and waits for the next interrupt. (c: BIOS) So:

- load the word before raising the interrupt;
- continue when the word is read, not when an EOI comes.

### 3.8 Abort

(a: DASD p24, EA p14) The controller stops the current command cleanly, then
interrupts with ID 9 and a status block showing how far the command got, and
clears busy. The host answers with an EOI.

- The BIOS never aborts; it resets. ABIOS sends an abort if an initialization
  command takes too long. (c)
- No abort has been seen on a real machine, and none has been tested. The emulation
  these notes come from ignores one: busy stays set until the host resets the
  controller. ABIOS does that next, so it should recover, but slowly. **(d)**
- For a write, stop at a block boundary; never leave half a block written.
  (a for soft reset: DASD p22; d for abort)

## 4. Commands

### 4.1 Summary

"Words" is the length of the command block. "Used by" lists what has been seen or
read in code; section 10 has the detail.

| Code | Command | Words | Data | Used by | If you leave it out |
|---|---|---|---|---|---|
| 01 | Read | 4 | To host | Everything (b) | Can't |
| 02 | Write | 4 | From host | Everything (b) | Can't |
| 03 | Verify | 4 | None | Start-up test, DOS format and verify (b) | Start-up error 10490 (c) |
| 04 | Write with verify | 4 | From host | ABIOS (c); not seen in a log | OS/2 writes with verify would fail (d) |
| 05 | Seek | 4 | None | Start-up test, benchmarks, DIAG (b) | Start-up error 10480 (c) |
| 06 | Park | 2 | None | INT 13h AH=19h (c) | "Unsupported" is survivable (d); success is easier |
| 07 | Get last command status | 2 | None | INT 13h AH=1Ch (c) | Refusable (d) |
| 08 | Get device status | 2 | None | INT 13h AH=10h (c) | "Drive ready" calls fail (c) |
| 09 | Get configuration, device 0 | 2 | None | BIOS, DOS, OS/2, DIAG (b) | No drive size |
| 09 | Get configuration, device 7 | 2 | None | Start-up test, DIAG (b) | Start-up test fails (c) |
| 0A | Get POS, device 7 | 2 | None | Start-up test, OS/2 (b) | No arbitration level |
| 0B | Translate RBA | 4 | None | INT 13h AH=1Ch (c) | Refusable (d) |
| 10 | Write buffer, device 7 | 2 | From host | Start-up test, DIAG (b) | Start-up error 10482 (c) |
| 11 | Read buffer, device 7 | 2 | To host | Start-up test, DIAG (b) | Start-up error 10482 (c) |
| 12 | Run diagnostic | 2 | None | Start-up test, DIAG (b) | DIAG fails (d) |
| 14 | Get diagnostic status | 2 | None | DIAG (b) | **DIAG fails with 01049940** (b: 55 SX) |
| 15 | Get manufacturing header | 2 | To host | INT 13h AH=1Bh (c) | Refusable (d) |
| 16 | Format unit | 2 | List from host, optional | INT 13h AH=1Ah (c) | Low-level format fails; DOS FORMAT doesn't need it |
| 17 | Format prepare | 2 | None | INT 13h AH=1Ah (c) | The same |
| 1A | Set max RBA | 4 | None | Nothing seen | Refusable (d) |
| 1B | Power saving mode | 4 | None | Nothing seen | Refusable: optional (a: DASD p32) |
| 1C | Power conservation | 2 | None | Nothing seen | Refusable: optional (a: DASD p32) |

DOS's FDISK and FORMAT and the OS/2 1.1 installer all worked on an emulation that
refused commands 16h and 17h. **(b: 55 SX)**

### 4.2 How to refuse a command

Interrupt with the right device number and ID E, and offer a normal 7-word block:
command status 0Eh, command error 03h ("not supported"), or 13h if the device
doesn't exist. (a: codes, DASD p51-52) Don't raise "data ready" first.

The BIOS turns that into INT 13h error 01h. (c: BIOS)

### 4.3 Reads and writes: 4601h, 4602h, 4603h, 4604h

(a: DASD p42-43, p48-49)

| Word | Contents |
|---|---|
| 0 | Command |
| 1 | Number of blocks |
| 2, 3 | RBA, low word first |

- Up to 65,535 blocks fit in word 1. EA p1 says up to 64K blocks, which suggests 0
  means 65,536. **(d)** The BIOS programs its DMA from the same number and can't
  mean that by 0. A controller that treats 0 as "bad parameter" can't write 32 MB
  by mistake. **(d)**
- **Check the range before saying "data ready".** If RBA plus count goes past the
  end, finish with ID C and device error 07h. IBM names the error (DASD p54) but
  not whether the blocks inside the range are transferred first. Refusing the
  whole command is what was built; no log shows a host depending on either. (d)
- Verify reads without transferring and without error recovery (a: DASD p43).
  There's no data-ready interrupt, only the result.
- Write with verify is a write, then a verify of the same blocks (a: DASD p49).

### 4.4 Seek: 4605h

(a: DASD p44) Same layout, word 1 reserved. Finish when the drive has arrived; an
emulation can finish at once. No minimum time was needed. (b: both machines)

Check the range here too. **(d)**

### 4.5 Information commands

All are 2 words with word 1 reserved and ignored (a: EA p24). Replies:

**Device status, 0608h** (a: DASD p57): 3 words: header, 0, and the device
status and error as in word 2 of the normal block. The BIOS needs bit 12
("ready") for its "drive ready" call. (c: BIOS)

**Drive configuration, 0609h** (a: DASD p55, Fig 55): 6 words.

| Word | High byte | Low byte |
|---|---|---|
| 0 | 06h | 09h |
| 1 | Spare sectors per cylinder | Flags: 4 = secondary map unreadable, 3 = no defects, 2 = skewed, 0 = retries off |
| 2, 3 | Number of blocks, low word first | |
| 4 | Number of cylinders | |
| 5 | Sectors per track | Tracks per cylinder |

Section 9 says what the host makes of it.

**Controller configuration, 06E9h** (a: DASD p56, Fig 56): 6 words.

| Word | Contents |
|---|---|
| 0 | 06E9h |
| 1 | 0 |
| 2 | Revision, low 16 bits |
| 3 | High byte: **buffer size code**. Low byte: revision, high 8 bits |
| 4 | High byte: second buffer size code (36h = 32 KB). Low byte 0 |
| 5 | 0 |

Section 9.3 covers the buffer size.

**POS information, 06EAh** (a: DASD p62, Fig 63): 5 words. The lower-numbered
register is in the **high** byte:

| Word | High byte | Low byte |
|---|---|---|
| 0 | 05h | EAh |
| 1 | POS 0 (9Fh) | POS 1 (DFh) |
| 2 | POS 2 | POS 3 |
| 3 | POS 4 | FFh |
| 4 | FFh | FFh |

It must report the **real, current** POS 2: the BIOS takes its DMA channel from
bits 5-2 of it. (c: BIOS)

**Last command status, 0607h** (a: DASD p36): the block of the *previous* command
for that device, including its own command code in word 0. The interrupt reports
how command 07h itself went.

### 4.6 Buffer commands: 06F0h, 06F1h

(a: DASD p41, p48) Word 1 is the number of blocks, at most 64. Data goes to or
from the controller's own buffer, from its start, never the disk. They run like
ordinary writes and reads: data ready, DMA, result.

The host must be able to write a number of blocks and read the same ones back. It
only ever asks for as many as the buffer size code says. (c: BIOS, DIAG)

### 4.7 Diagnostics: 0612h, 06F2h, 0614h, 06F4h

Word 1, low byte (a: DASD p43-44, Fig 42; p63-65):

| Code | Test | Device |
|---|---|---|
| 0 | Invalid | |
| 1, 2 | Retries off, on | Drive |
| 3 | Read and write in the reserved test cylinder | Drive |
| 4 | Random seeks for 30 s | Drive |
| 5 | Verify the whole disk | Drive |
| 6 | Self test | Controller only |
| 7, 8 | Read-ahead off, on | Drive |

- An emulation can do nothing and report success. The Model 70's diagnostics
  passed that way. **(b: Model 70, DIAG)** Code 5 could honestly read the whole
  disk; nobody requires it. (d)
- Codes 0 and above 8: command block error, command error 01h. (a for 0 being
  invalid; d for the rest)
- Code 6 to the drive, or another code to the controller, is IBM's "only accepted
  by device 7". (a: DASD p65) Refusing it with command error 13h is a guess. (d)

**Diagnostic status, 0614h and 06F4h** (a: DASD p58-60, Figs 58-60): 7 words. Words
0-2 as normal. Word 3 has the power-on error in the high byte and the test error
in the low one, both 0 when all is well. Word 4 holds the last diagnostic code
run. Words 5 and 6 are reserved.

DIAG checks that both bytes of word 3 are 0. (c: DIAG) **Answer it for device 7 as
well as device 0**: refusing 06F4h gave error 01049940 on the 55 SX. (b)

### 4.8 Translate RBA: 460Bh

(a: DASD p47-48) Returns the absolute block address, counting spares and defects,
in the "last RBA" words. For an emulation without defects, the same number back is
a consistent answer. (d)

EA Fig 33 prints a length of 2 words and then shows four. The BIOS sends 460Bh
with four (c), so follow the length bits.

### 4.9 Format prepare and format unit: 0617h, 0616h

(a: DASD p32-36, EA p30-34)

- Format prepare's word 1 is 55AAh. It must come immediately before format unit;
  any other command between them cancels it, and format fails with command error
  07h.
- Format unit's word 1:

| Bits | Meaning |
|---|---|
| 12 | Periodic interrupts (section 3.7) |
| 11 | Surface analysis first |
| 10 | Update the secondary defect map |
| 9 | Ignore the secondary map |
| 8 | Ignore the primary map |
| 7-0 | Blocks of defect list that follow by DMA: 0, 1 or 2 |

- The list is absolute block addresses, two words each, low word first,
  ascending; unused words FFFFh; the last byte of each block makes the block's
  bytes sum to 0.
- IBM's text disagrees on how many fit: 254 in all (DASD p35) or 126 (EA p34). Two
  blocks of 512 bytes hold 127 addresses each, less the last word pair for the
  checksum, so DASD's figure is right and EA's looks like the figure for one
  block. (d)
- EA p34 also describes a 32-bit checksum in one paragraph and a byte checksum in
  another. DASD keeps only the byte one.

Nothing here has been tested. **(d)** If it's implemented, it must really erase the
disk; reporting success without doing so would mislead. Refusing is safer.

### 4.10 Set max RBA: 461Ah

(a: DASD p44-47) Lowers the highest RBA the host may use, to reserve the end of
the drive for the system. Section 9.5 has the details. Neither BIOS sends it. (c)

### 4.11 Power commands: 061Ch, and 1Bh

(a: DASD p39-41) 061Ch's word 1 is 0 for idle or 2 for standby. 1Bh sets (option
bit 11 = 0) or reads (1) the idle time before standby, in seconds, in word 3; 0
turns it off. Both are optional.

## 5. Data transfer

### 5.1 How the host sets it up

(c: BIOS, ABIOS; b: confirmed by logs)

1. The controller raises "data ready" (ID B), **once per command**, not once per
   block.
2. The host reads the interrupt status. No EOI.
3. It programs its DMA channel for the *whole* command: blocks times 256 words.
4. It writes 03h to control: DMA and interrupts on.
5. It waits for the result interrupt.

The DMA channel number equals the arbitration level from POS 2. (c: BIOS) On both
machines that was 5. Levels 0 and 4 belong to channels whose level can be
changed, 1-3 and 5-7 to channels fixed to their own level. (a: M55 p3-4,
Table 3-1)

So the controller must keep up a transfer across all blocks without further
prompting, and must never move more or fewer words than blocks times 256.

### 5.2 Programmed I/O

With DMA enable off, the host may read or write 3514h itself, watching status
bit 1. Bytes or words are allowed. (a: DASD p26) Nothing seen does. **(b, c)** An
implementation must decide what an 8-bit access does; IBM doesn't say how bytes
are paired. Treating two 8-bit accesses as one word, low byte first, is the
natural reading. **(d)**

### 5.3 DMA requests

- Request the bus only when DMA is enabled **and** a transfer is ready. ABIOS
  switches DMA on with nothing to transfer and expects nothing to happen.
  (c: ABIOS)
- It's safe to hold the request back until the host has read the "data ready"
  interrupt status. It was tried as a cure for the OS/2 hang and turned out not
  to be needed once terminal count was right. Both ways work.
  (b: both machines, DOS and OS/2 1.1)

### 5.4 Arbitration

(a: HI, arbitration p23-30, Figs 13 and 32; p62-63)

The names T40 and so on are IBM's, from the timing tables.

| Rule | Limit |
|---|---|
| Release the bus after `-PREEMPT` (T40) | 7.8 us at most |
| `ARB/-GNT` goes high after the end of a transfer (T41) | **30 ns at the earliest** |
| Drive the arbitration level after `ARB/-GNT` goes high (T43) | 50 ns at most |
| `-BURST` released after `-TC` (T54) | 30 ns at most |
| `-TC` before the end of `-CMD` (T52) | As little as 30 ns; 15 ns in an extended cycle |

What that means in practice:

- **After the last word, the request must be gone within 30 ns** of the end of the
  transfer. Otherwise the card competes for, and wins, a bus it has no use for.
  A request that goes through a clock synchronizer first is too slow.
- **A grant lasts only until the next arbitration.** After winning, the card must
  consider itself selected for DMA until `ARB/-GNT` next goes high, and not a
  moment longer, or it will answer other devices' cycles.
- The Model 70 arbitrates again after **every** transfer that isn't part of a burst.
  (b: Model 70, oscilloscope)
- During DMA the card is selected by having won arbitration; the I/O address isn't
  its own. (a: HI)

**Fairness:** with it on, a card that has been preempted waits until `-PREEMPT` is
no longer active before it competes again. (a: HI p30) Remember the bit's
opposite sense on DDFF (section 1.2).

### 5.5 Terminal count

**With POS 3 bit 6 = 0, terminal count must clear DMA enable**, visibly, in status
bit 7. (a: DASD p13, p19, Fig 10, which says to leave the bit 0 to prevent
unwanted requests) The configuration program leaves it 0 (section 1.4).

Why it matters (c: ABIOS; b: 55 SX, OS/2 1.1 hung without it): ABIOS reads status
bit 7 before each command. If DMA is off it writes 01h to control. If it's still
on, it leaves it alone, so for the next transfer the card asks for the bus as soon
as it's ready, before the DMA controller has been programmed. Nothing can answer,
and the machine hangs. The BIOS writes control for every command, so DOS never
notices.

**How to detect it:** `-TC` can come as late as 30 ns before `-CMD` ends, when the
cycle's address and status lines may already have changed. Decide at the *start*
of the cycle whether it's a DMA transfer to this card, and use that. A version that
looked at the address lines when `-TC` arrived worked in simulation and failed on
the 55 SX. **(b)**

DMA enable then stays off until the host writes control again. **(d)**

### 5.6 Bursts

| | DF9F | DDFF |
|---|---|---|
| Length | 64 words (a: DASD p26) | 8, 16 or 24 words (a: EA p11) |
| Between bursts | Optional pause of 16, 24 or 30 us (a: DASD p26-27) | Not described |

- A burst ends with the last word, after 64 words, at terminal count, or when
  another device asserts `-PREEMPT`.
- After `-PREEMPT`, DASD offers three choices through POS 4: stop at once (within
  two bus cycles), or carry on for 3 or 6 us. (a: DASD p28-29, Figs 15-17) All are
  inside the 7.8 us limit.
- `-BURST` has to go inactive before the DMA controller starts the cycle after the
  last one wanted. In practice, release it during the one before. (d; done that
  way, b: both machines)
- `-BURST` must not come back after a short `-TC`. Hold it released until the next
  arbitration. (Seen in simulation only)

### 5.7 What a real machine does with the bus

(b: Model 70, oscilloscope)

| Without bursts, per word | Time |
|---|---|
| Arbitration | 450-950 ns |
| Grant to the start of the I/O read | About 370 ns |
| I/O read | About 100 ns |
| Memory write | About 200 ns |
| To the next arbitration | About 180 ns |
| **Total** | **1.4-1.9 us** |

In a burst, a word takes about 0.5 us, IBM's own figure (a: DASD p26). The system
board asserts `-PREEMPT` about 1.3 us into every grant. If the card lets go at
once, a grant carries 3 words in 2.6 us, or 0.91 us a word on average.

### 5.8 When a write is finished

The result interrupt tells the host its data is stored. An emulation on flash
memory must finish the media's own write before raising it. (d; b: bug 12)

Raising the interrupt first and finishing during the host's EOI was tried, with
the next command held off until the media was done. It made small writes faster
(section 11.3) and left about 1 ms in which a power cut would lose data the host
thinks is safe. (b: Model 70)

### 5.9 Partial transfers and errors

- **Read error partway:** stop at the failing block (a: DASD p42). Finish with ID C,
  the device error, the number of blocks left and the last RBA. The DMA channel
  is left partly used. The BIOS masks it after every call. (c: BIOS)
- **DMA error (ID D):** the host should repeat the whole command. (a: DASD p16) How
  an IBM controller detects one isn't documented. A transfer that stops moving is
  one candidate. (d) The BIOS reports it as error 08h. (c)
- **Early terminal count:** the DMA count is smaller than the command. This can't
  happen with either BIOS, which use one number for both. (c) An ID D result is
  the reasonable answer. (d)
- **Reset during a transfer:** stop requesting the bus at once. For a write, finish
  the current block, then stop. (a: DASD p22)
- Before reporting an error for flash media, retry. Nothing notices a retry of a few
  milliseconds. (b: both machines)

## 6. Interrupts

- Level 14, shared and level-sensitive, as on every Micro Channel interrupt.
  (a: HI for sharing; b: both machines for the level) The BIOS handler reads status
  bit 0, and if it's clear passes the interrupt to the next handler. ABIOS's
  handler does the same. (c)
- Drive the line only while the card is enabled in POS, interrupt enable is on
  **and** status bit 0 is set.
- **Reading 3513h must release the line before the handler ends**, that is, within
  the read cycle. If it's still active, the interrupt fires again. (d)
- **Raise:** data ready, a result, reset complete, periodic format, attention error.
  Exactly one interrupt for each.
- **An interrupt that arises while interrupts are off isn't lost:** bit 0 stays set,
  and the line goes active when the host enables them. The BIOS reset code
  depends on bit 0 (c); the second half is ordinary level-sensitive behaviour (d).
- No interrupt while a command or status block is being transferred, that is, while
  busy is set (a: EA p14, p16), except for reset complete, which comes *with* busy
  set (a: DASD p22-23).
- **Extra interrupts** are harmless to the BIOS handler if status bit 0 is clear, but
  one with bit 0 set and an unexpected ID is taken as the result of the current
  command. (c) ABIOS checks the device number, and puts aside an interrupt for a
  device it isn't waiting for. (c)
- **Lost interrupts** cost the host its full timeout: about a minute for the BIOS, 17 s
  and up for ABIOS (section 8).

In 2,897 commands under DOS, the BIOS read the status register exactly twice while
each ran, once per interrupt. (b: DOS; at least 248 of them on the 55 SX) More reads mean the host is
polling, fewer mean it missed something, which makes this count a good health check
for a new implementation.

## 7. Resets

### 7.1 The three kinds

| | Channel reset | Control bit 7 | Attention, code 4 |
|---|---|---|---|
| IBM's name | Hardware or power-on | Hard | Soft |
| POS | Cleared (a: EA p10 for enable) | Kept (a: DASD p13) | Kept |
| Control register | Cleared (d) | Cleared (d) | Not stated |
| Flags, interrupts, status | Cleared | Cleared | Cleared |
| DMA request, arbitration | Dropped | Dropped | Dropped |
| Write in progress | Not stated | Not stated | Current block finished (a: DASD p22) |
| Self test | Yes (a: DASD p22) | Yes | Yes, except on DDFF after a good hard reset (a: EA p47) |
| Recalibrate | Yes | Yes | No (a: DASD p22) |
| Max RBA | Saved value | Saved value | Unchanged (a: DASD p47) |

All three then end the same way (a: DASD p22-23, p66-67):

1. Busy is set.
2. The controller tests itself.
3. It offers a one-word status block, E0h plus an error code in the low byte and 01h
   in the high one: 01E0h when all is well. (DASD p61, Figs 61-62)
4. It interrupts with **EAh**, or FAh if it failed its tests.
5. Busy **stays set** until the host sends the EOI, E2h. Then it clears.

If the tests failed, only another reset or "get diagnostic status" is accepted.
(a: DASD p23)

**Channel reset must really reset the card.** That matters most for a card that can
have power from elsewhere (a USB port, say) while the PS/2 is off: it comes back
with the previous session's POS, DMA and arbitration state. On the 55 SX that
stopped the machine during its start-up test. **(b)**

It should be latched, not sampled: control bit 7 is set for as little as 60 us, and
a busy processor can miss it. (c: ABIOS)

**Clear status bit 0 as soon as either reset is requested.** The host polls that bit
for the "reset complete" interrupt, so one left over from before would be taken
for it. (d, from c: BIOS)

### 7.2 What the host expects at power-on

(c: BIOS; b: Model 70 for the times)

- The channel reset pulses several times at power-on: three in each of the logs
  kept. Each must start the reset again.
- The controller finishes its reset, with EAh waiting, **while it's still
  disabled**. The BIOS then configures POS, and looks at it about 25 s after the
  last reset pulse. (b: Model 70, a cold start with its memory test)
- So the waiting interrupt must survive POS being written and the card being
  enabled.
- During the first second after a channel reset a card may read back an ID of 0000
  to say "not ready yet". (a: HI p66, Fig 34) After that it must show its real ID.
- The BIOS waits up to about 60 s for status bit 0. Then the interrupt status must
  be exactly EAh. It doesn't read the reset status word. It sends E2h.

### 7.3 Resets while running

| Who | Does what (c) |
|---|---|
| BIOS, INT 13h AH=00h or 0Dh | Control = 00. If not busy: E4h. If busy, or if the soft reset fails: control = 80h for about 240 us, then 00 |
| BIOS, INT 13h AH=14h | Always the hard one |
| ABIOS | E4h first, 2 s; then control = 80h for about 60 us, 6 s to finish, up to about 10 times |

After writing 80h and then 00h, the control register is 00: interrupts are off, so
the host must poll status bit 0.

If the BIOS never gets its EAh it reads 3510h once, sends E2h anyway and reports
error 05h. (c)

**Soft resets are normal traffic.** Starting DOS on the Model 70 sends three: one
right after the start-up test, one 1.6 s later, and one while loading. **(b)** They
aren't a sign that something is wrong.

### 7.4 How long a reset may take

| Limit | Value | Source |
|---|---|---|
| Power-on | About 60 s, but see 7.2 | (c) BIOS |
| Soft reset, INT 13h | About 60 s | (c) BIOS |
| Soft reset, OS/2 1.x | 2 s | (c) ABIOS |
| Hard reset, OS/2 1.x | 6 s | (c) ABIOS |
| During its initialization, ABIOS | Perhaps 6 s | (c) ABIOS |

An answer after about 0.24 ms works. (b: Model 70) Section 8.3 covers answers
that are faster still.

## 8. Timing

### 8.1 Limits the host enforces

The BIOS measures time by counting changes of a refresh signal, about 15 us each;
"1 s" is 65,536 of them. So the BIOS values are real time and don't depend on
processor speed. The ABIOS polls marked * count loops, and do. All **(c)**.

| What the controller must do | BIOS | ABIOS |
|---|---|---|
| Clear busy (for ABIOS, and pending) before a new command | About 1 s | 65,536 polls*, then an error |
| Set busy after attention | **At once** | At once |
| Take each command word | About 1 s | Two tries of 65,536 polls* |
| Reply to an information command | About 60 s | About 0.1 s* during initialization |
| Offer each status word | About 1 s | 65,536 polls* |
| Data ready, or a result | About 60 s; can be changed through INT 13h AH=1Ch | 17 s plus 1 s per 1,500 blocks |
| Recover from a reset | About 60 s | 2 s soft, 6 s hard |

IBM's own figures: ready for attention within 500 ms unless aborting or resetting
(a: DASD p23); the BIOS waits 4 s for busy and 1 s for a command word (a: EA p6).
**Differs from IBM:** these two BIOSes wait only 1 s for busy.

**Aim for:** a command word taken within 50 us, information commands within 1 ms,
soft reset within 1 ms, hard reset within 100 ms. If the media needs longer to
start after a hard reset, complete the reset first and make the first command
wait. (d)

ABIOS's 0.1 s limit matters most. If information commands (06EAh, 0609h) are
answered late it aborts, then resets, up to several times. (c) They must not wait
for the media.

### 8.2 What was normal

(b: Model 70, DOS, host side of the times)

| From | To | Time |
|---|---|---|
| EOI | Next attention | About 80 us |
| Attention | Two-word command complete | About 100 us |
| Attention | Four-word command complete | About 180 us |
| Command | EOI, information command | 160-260 us |
| Command | EOI, one-block read | 0.8-0.9 ms |
| Command | EOI, four-block read | 1.5-1.6 ms |

### 8.3 Is too fast ever a problem?

| What was fast | Result |
|---|---|
| Data ready after 0.2 ms, where a real drive takes milliseconds | Fine. Adding a 2 ms delay changed nothing (b: 55 SX, OS/2 1.1) |
| Seek done at once | Fine (b: both) |
| Reset complete about 1 us after the request | **Not settled** |

On the last: a boot of the Model 70 with a 1 us reset answer went wrong, and it
looked as if the BIOS had missed the interrupt and sent a second reset. The next
version waited about 40 us, and that boot went further. But successful boots have
the same resets (section 7.3), and data errors were found in the same period, so
the fast answer was probably not to blame. **(d)** Waiting 40 us costs nothing, and
that's what all successful boots have done.

### 8.4 Bus timing

Everything at the connector (section 5.4 and the basic I/O cycle in HI) must be met
by hardware. The limits most often broken:

| Rule | Consequence |
|---|---|
| Write data is only guaranteed at the start of `-CMD`, with 0 ns of setup, and held 30 ns after its end | Capture it at the **end** |
| Address and status are held only 30 ns after `-CMD` starts | Latch them at the **start** |
| Every selected card drives `-CD SFDBK` | It isn't optional |
| `-CD DS 16` must be answered for the 16-bit registers | From the address, before `-CMD` |

(a: HI, basic transfer timing)

## 9. Geometry, configuration and the reserved area

### 9.1 What the host makes of the size

(c: BIOS; ABIOS uses the same 64 and 32)

- Both use a fixed translation: **64 heads, 32 sectors per track**, whatever the
  configuration block says. One logical cylinder is 2,048 blocks, 1 MB.
- RBA = ((cylinder x 64) + head) x 32 + sector - 1.
- Cylinders = blocks / 2,048, rounded down, and at most 1,024 through INT 13h
  AH=08h. So INT 13h reaches 1 GB, and blocks beyond the last whole 2,048 can't be
  reached by cylinder number.
- AH=15h returns the full block count.
- A capacity of 0 gives error 07h.
- Only words 2 and 3 of the configuration block, the number of blocks, were seen to
  matter.

**So make the capacity a multiple of 2,048 blocks.** The disk images used in testing
were (for example 311,296 blocks, 152 cylinders). (b)

The physical geometry in words 4 and 5 should be plausible: cylinders x tracks x
sectors at least the number of blocks. (d) DOS programs that show it may use it.

### 9.2 Two capacities

Bit 11 of the "get configuration" command chooses (a: DASD p37, Fig 30):

| Bit 11 | Capacity reported |
|---|---|
| 0 (0609h) | Physical |
| 1 (0E09h) | "Pseudo": the limit set with "set max RBA" |

DASD p30 calls bit 11 reserved in general; Fig 30 gives it this meaning for this one
command. The BIOS, ABIOS, OS/2 1.1 and the diagnostics all send 0609h, so they ask for
the **physical** size and wouldn't see a reserved area. (b, c) Without command 1Ah the
two are the same.

### 9.3 The buffer size code

High byte of word 3 in the controller configuration. IBM documents only 30h, "16 KB
or more". (a: DASD p56) The BIOS and the diagnostics know six (c: BIOS, DIAG):

| Code | 30h | 31h | 32h | 33h | 34h | 35h |
|---|---|---|---|---|---|---|
| Blocks | 32 | 1 | 2 | 4 | 8 | 16 |

- The start-up test writes and reads that many blocks with 06F0h and 06F1h, and
  compares them. So the code must not promise more than the buffer holds.
- 31h, one block, passes the start-up test on both machines and the Model 70's
  diagnostics. **(b)**
- **Never return a code outside this range.** The BIOS doesn't check for values below
  30h and would use whatever lies before its table. (c: BIOS) DDFF's documented
  reply has 0 or a revision number there (a: EA p39), which is another reason to
  think a real DDFF returns more than its manual says. (d)

### 9.4 Defects

(a: DASD p69-79)

- The host never sees defects: the controller maps around them.
- A real drive has, after the data area, a spare cylinder, a test cylinder, and a
  cylinder each for the secondary and primary defect maps, none readable with
  ordinary commands.
- The primary map comes from the factory and can be read with command 15h. The
  secondary map is built by format unit.

An emulation needs none of this. Set the "no defects" flag (bit 3 of word 1) in the
drive configuration, leave the other flags 0, and refuse command 15h, or return a
map with no entries in the format of DASD Figs 66-67. (d)

### 9.5 The reserved area and IML

"Set max RBA" hides the end of the drive from normal use (a: DASD p45-47):

- The new limit must be above 1000h and at most the physical maximum.
- With the save bit set it's stored on the drive and reloaded at every hard reset or
  power-on. Without it, it lasts until then. A soft reset doesn't change it.
- Format unit ignores the limit and **destroys** the reserved area.

IBM used an area like this for the system programs of machines that load their BIOS
from disk (IML). **(d)** Neither ROM read here is from such a machine, neither sends
command 1Ah, and nothing about IML has been tested. For a 55 SX or Model 70 it isn't
needed.

## 10. What each piece of software does

### 10.1 The BIOS start-up test

(c: BIOS; b: the same sequence in logs from both machines)

| Step | Command | Fails if | Error |
|---|---|---|---|
| 1 | Wait for EAh, send E2h | Another value, or none in about 60 s | 10483 |
| 2 | 06EAh, POS | | |
| 3 | 06F2h code 6, self test | Fails, unless the low byte of status word 3 is 1Eh | |
| 4 | 06E9h, controller configuration | Buffer code above 35h | |
| 5 | 06F0h then 06F1h, seven patterns | Data differs | 10482 |
| 6 | 4605h, seek to RBA 0 | Fails | 10480 |
| 7 | 4603h, verify 1 block, then 2, at RBA 0 | Fails | 10490 |
| 8 | **4625h, seek on device 1** | **Succeeds on a one-drive controller** | |
| 9 | If step 8 succeeded: the same tests for drive 2 | Fails | 10481, 10491 |
| 10 | Soft reset (E4h) | | |

- The patterns in step 5 are AA55h, 55AAh, FF00h, 00FFh, FFFFh, counting bytes
  without 0, and 0000h.
- **Step 8 is how the BIOS counts drives.** Attention is 21h and the block 4625h.
  Answer with device 1 in the interrupt status, ID E, and command error 13h.
  Error 03h worked too. (b: both machines) What a real DBA-ESDI drive answers
  hasn't been checked.
- When drive C fails, the BIOS sets bit 3 of setup memory byte 0Eh (a: M55 p3-19 for
  the bit).

### 10.2 ABIOS, and so OS/2 1.x and 2.x

**(c: ABIOS)** throughout, unless tagged. OS/2 1.1 uses ABIOS for the disk; its
commands in the logs match. (b: 55 SX) OS/2 2.1's driver has no ESDI register
addresses in it and calls ABIOS through the system's ABIOS services.
(c: OS2DRV) So OS/2 2.x should place the same demands as 1.x. (d) OS/2 2.1 or 2.11
(probably 2.11) has been installed on the Model 70 and starts most of the time, but
not always. (b: Model 70) Whether the disk emulation causes the failed starts isn't
known (section 13).

**Looking for a second controller.** ABIOS supports two, at 3510h and 3518h, with two
drives each. To test for one at 3518h it:

1. writes 02h (DMA enable) to 351Ah and 00h to 3512h;
2. reads 351Ah: bit 7 must be 1;
3. writes 00h to 351Ah, reads it: bit 7 must be 0;
4. repeats up to four times;
5. then needs status bit 0 set and an interrupt status of EAh, sends E2h, and reads the
   reset status word (section 3.6).

The test is built to tell three cases apart. An empty address reads FFh both times, so
it fails step 3. A single card that answers at both addresses has its DMA enable
cleared again by the write to 3512h, so it fails step 2. Only a second controller
passes.

**Initialization.** It sends 06EAh, 0609h and 0629h (configuration of device 1) with
interrupts off, polling, within tight limits (section 8.1). 0629h must be refused.
In the logs, OS/2 1.1's initialization shows as 06EAh and 0609h. (b: 55 SX)

**Running.** It waits for busy and pending to clear, writes attention, checks DMA
enable (section 5.5), sends the command, and handles interrupts as in section 3.5.

**Recovery.** Abort (only during initialization), then a soft reset, then hard
resets (section 7.3).

### 10.3 DOS

(b: both machines, MS-DOS) DOS goes through INT 13h. A normal session uses only:

| Command | For |
|---|---|
| 4601h | Reads, mostly 1-4 blocks while starting, longer for file reads |
| 4602h | Writes |
| 0609h | Size, while starting |
| E4h | Soft resets |

CHKDSK, FORMAT, FDISK and copying needed nothing more. Disk benchmarks add 4605h and
4603h. Other INT 13h functions map to commands like this (c: BIOS):

| AH | Command | | AH | Command |
|---|---|---|---|---|
| 02h | 4601h | | 10h | 0608h |
| 03h | 4602h | | 11h | Seek to 0 |
| 04h | 4603h | | 14h | Hard reset |
| 08h, 15h | 0609h | | 19h | 0606h |
| 0Ch | 4605h | | 1Ah | 0617h, then 0616h |
| 0Eh | 06F1h | | 1Bh | 0615h |
| 0Fh | 06F0h | | 1Ch | Everything else, below |

AH=1Ch, by AL: 1-5 run that diagnostic on the drive; 6 runs the self test; 8 is
0607h, 9 is 0608h, Ah is 0609h, Bh is 06E9h, Ch is 06EAh, Dh is 0614h, Eh is 460Bh,
Fh is 06F4h; 10h and 11h read and set the timeout. BI doesn't describe AH=1Ch.

**How results become INT 13h errors** (c: BIOS):

| Interrupt ID | INT 13h error |
|---|---|
| 1, 5, 8, 9, A | 00h, success |
| 3, 7 | 11h, data corrected |
| D | 08h, DMA overrun |
| E | From the command error: 01h for 01, 03 and 13h; others vary |
| C | From the device error, below |
| Others | 20h, controller failure |
| No interrupt | 80h, timeout |

| Device error | 01 | 02 | 03 | 04 | 05 | 06 | 07 | 09 | 0D | 0E | 10 | 11 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| INT 13h error | 40h | 20h | 04h | 02h | 10h | 10h | 01h | 0Ah | CCh | BBh | AAh | 40h |

Reporting a success with a warning (ID 8) is still a success to DOS, so a data error
must be ID C.

### 10.4 The Reference Diskette

**Configuration** (b: 55 SX): reads the POS information, seeks, resets, and reads
and writes RBA 0. Section 1.4 has the POS settings it chose.

If it asks for a description file on a card that shows the right ID, suspect the ID
as *read*: see bug 5.

**Diagnostics** (c: DIAG; b: Model 70, passed). They work through INT 13h, mostly
AH=1Ch, not through the registers. In order:

1. Finds the controller by ID.
2. Drive configuration and seek, then diagnostics 0612h with a 0614h after each.
3. Self test 06F2h and its status 06F4h. Both error bytes must be 0; a test error of
   1Eh is accepted.
4. Controller configuration for the buffer size.
5. The buffer test: 129 rounds of seven patterns, 903 writes and 903 reads, checking
   each time that the data is right and that the read **stops exactly at the end of
   the buffer**.
6. More drive diagnostics, and a reset.

For a DDFF that reports a 32-block buffer there's an extra buffer test. (c: DIAG)

Errors: 01049940 on the 55 SX came from refusing 06F4h. (b) The 55 SX hasn't been
tried since that was fixed; the Model 70 passes.

### 10.5 OS/2 1.1

(b: 55 SX, installed and booted; Model 70, booted) Its loader uses INT 13h, then
ABIOS takes over. Hundreds of reads and writes per boot, no commands beyond DOS's
plus 06EAh. What it needs that DOS doesn't: DMA enable cleared at terminal count
(section 5.5).

## 11. Bugs found

Each was found while getting an emulated drive to work in the 55 SX and Model 70.
The machine it was seen on is in italics; without one, it turned up in simulation or
review. "Test" is how to check a new design for it.

### 11.1 Behaviour the host could see

**1. OS/2 1.1 hung after its first read.** *55 SX.*
- Seen: logo, then a black screen. The first read of RBA 0 was fine; the second never
  moved a word, and the host never read its "data ready" interrupt.
- Cause: DMA enable stayed on after terminal count (section 5.5).
- Correct: terminal count clears it when POS 3 bit 6 is 0.
- Test: after a DMA read, status bit 7 is 0 without the host writing control. Then
  start another read *without* touching control: the card must not ask for the bus.

**2. The first cure for bug 1 worked in simulation, not in the 55 SX.** *55 SX.*
- Cause: `-TC` came after the address and status lines had changed, so the card no
  longer recognized the cycle as its own.
- Correct: decide at the start of the cycle.
- Test: in simulation, assert `-TC` as late as IBM allows, with the address lines
  already changed. A bus model that's kinder than IBM's limits hides this.

**3. A cold start stopped when the card had kept its power.** *55 SX.*
- Seen: hung after the memory test. Without the other power source it started.
- Cause: channel reset didn't clear POS, the control register or the arbitration
  state, so the card came back enabled and perhaps asking for the bus. That this
  state was the cause is an inference, but the fix was the only change. (d)
- Correct: section 7.1.
- Test: leave the card enabled, with DMA on and a transfer waiting. Pulse channel
  reset. It must be disabled, idle and silent.

**4. The first channel reset cure relied on the processor noticing.**
- Cause: resets can be short, and several come in a row.
- Correct: hardware clears the state and remembers that a reset happened.
- Test: pulses of 1 us, and three pulses in quick succession. (d for the short one;
  the repeats are b: Model 70)

**5. The Model 70 read the card's ID as FF9F.** *Model 70; the 55 SX was fine.*
- Seen: start-up error 165, and a request for a description file it then ignored.
- Cause: for an 8-bit read at an odd address, the Model 70's system board copies the
  low data byte to the high one on the bus. The card was driving FFh there, and won.
- Correct: during 8-bit reads, drive only D0-D7, or the same byte on both halves.
- Test: with two drivers modelled on D8-D15, check for conflicts on odd reads. On the
  machine: DEBUG, `o 96 0b`, `i 100` to `i 103`, then `o 96 0`. (0Bh selects slot
  4, the drive's connector, on both machines.)

**6. The last block of a read was cut short.** *Model 70, 8 of about 45 reads.*
- Seen: the machine started and seemed well. Only a count of the words the host had
  taken showed that the last block of a read was cut off after 3-6 words. An earlier
  start had gone wrong, probably for the same reason. (d)
- Cause: the end of a read was judged from two facts looked at one after the other,
  "no request waiting" and "buffer empty", while the last words were still moving.
- Correct: decide from one consistent snapshot, or count the words the host has
  actually taken.
- Test: many long reads at full speed with random delays, checking the word count.

**7. The status register could change while being read.**
- Cause: its bits were connected straight to signals from another clock.
- Correct: capture all eight at the start of the read.
- Test: change every flag during a read; the value must be the old or the new one,
  not a mixture. (Seen in simulation; never tied to a real failure)

**8. Unread status stayed on offer.** *55 SX, OS/2 1.1.*
- Seen: "status full" still set as the next command began. Not the cause of the hang.
- Correct: section 3.6.
- Test: skip the status block after a read, send EOI, check status bit 3.

**9. The diagnostics stopped with 01049940.** *55 SX.*
- Cause: "get diagnostic status" was refused for device 7, and a controller diagnostic
  finished with device 0 in its interrupt status.
- Correct: sections 4.7 and 2.5.
- Test: 06F2h must give E1h; 06F4h must give a block with word 3 = 0 and word 4 = 6.

**10. The last words of a block were wrong after resets or errors.**
- Cause: a buffer kept words from an abandoned transfer.
- Correct: every reset, abort and error empties it.
- Test: reset partway through a read and a write, then transfer known data. (Seen in
  simulation)

**11. Media fitted late was never noticed.** *Card with its own power source.*
- Seen: the drive answered but had no disk until the card itself was restarted.
- Correct: look for the media again at every hard reset, and answer "not ready" (device
  error 10h) until it's there. Protocol handling must work without media.
- Test: power on without media; the start-up test must report a drive error, not hang.

**12. The last write before switching off was lost.** *Model 70.*
- Seen: a file's directory entry kept its old size, though the write had been
  acknowledged a minute before the power went.
- Cause: the flash card's multi-block write had been left open, waiting for more.
- Correct: section 5.8.
- Test: write one block, wait for the result, cut the power at once, read the media
  elsewhere.

**13. One bad block or a moment's delay in the media failed a whole command.**
- Correct: retry a few times; report the RBA and blocks left if it still fails.
- Test: a media model that returns bad checksums, short blocks and long delays.

**14. A read past the end of the disk returned nonsense.**
- Correct: device error 07h, before any data (section 4.3).
- Test: last block; last block plus one; a transfer across the end; RBA FFFFFFFFh,
  where adding the count overflows.

**15. An old error code appeared in later, successful status blocks.**
- Cause: the code from the refused seek to device 1 was never cleared.
- Test: a refused command, a good one, then read its whole block.

### 11.2 Found by checking against IBM's limits

These failed in simulation at IBM's limits, or by reading the design. None was tied to
a failure in a real machine.

| Bug | Correct behaviour | Test |
|---|---|---|
| 16. Write data captured at the start of `-CMD` | Capture at the end | 0 ns of setup, 30 ns of hold |
| 17. DMA request dropped 40-60 ns after the last transfer | Within 30 ns | Arbitrate again 30 ns after the transfer |
| 18. The card thought it was still selected for DMA after its grant ended | End it at the next arbitration | Another device's I/O cycle straight after |
| 19. It answered at the alternate address as well | Only the selected one | Read 351Ah with POS 2 bit 1 = 0 |
| 20. `-CD SFDBK` wasn't driven | Whenever selected | Check on every cycle |
| 21. A card that needs setting up ignored `-CD SETUP`, so had no ID | ID and POS always answer in setup | Read the ID of a disabled card |
| 22. `-BURST` came back briefly after a short `-TC` | Stay released until the next arbitration | `-TC` in the middle of a burst |
| 23. The first word of a command was lost if it came right after an EOI | Clean up before clearing busy | EOI, attention and command word in consecutive cycles |

**Reported but never reproduced:** the original design's notes mention writes
occasionally shifted by one byte. Hours of copying have never shown it
(section 11.4). 8-bit DMA was ruled out as the cause: it would insert bytes, not shift them.

### 11.3 Inefficiencies

| What | Effect | Better |
|---|---|---|
| One word per bus grant | 1.4-1.9 us a word (b: Model 70) | Bursts: 0.5 us a word |
| Fetching each word from the media side on demand | 0.7 MB/s in the 55 SX | Two sector buffers, one filling while the other empties |
| Releasing the bus at once on `-PREEMPT` | 3 words per grant on the Model 70 | Carry on for 6 us: 39% faster on 4 KB reads, 49% on 64 KB |
| Closing the media's write before every result | 0.84 ms of a 2.75 ms, 4 KB write | Overlap it with the host's EOI (section 5.8) |
| One media command per block | Most of the time on small blocks | One media command for the whole request |

**On the 6 us:** the Model 70 leaves POS 4 at 00, which asks for release at once, so
using 6 us **goes against the setting**. It's within the 7.8 us every master is
allowed. The risk is to other cards. One diskette format on the Model 70 failed twice
while the disk was busy, then passed three times with the same 6 us setting; the
diskette drive had just been repaired. (b) Make it switchable.

### 11.4 Throughput reached

DiskMeter 1.3 under DOS: random / sequential / buffered, KB/s. **(b)** throughout.

| Design | 55 SX | Model 70 |
|---|---|---|
| One word at a time, each fetched on demand | 686 / 671 / 690 | 960 / 990 / 998 |
| Sector buffers, no bursts | 1107 / 1100 / 1151 | 1110 / 1062 / 1108 |
| Sector buffers and bursts, release at once | 2108 / 2266 / 2305 | 1956 / 2067 / 2102 |
| The same, media handled in the FPGA | | 2159 / 2174 / 2177 |
| The same, release after 3 us | | 3008 / 3042 / 2520 |
| The same, release after 6 us | 2222 / 2241 / 2432 | 3556 / 3206 / 3213 |
| *McIDE adapter, for comparison* | *1867 / 1876 / 2005* | *2477 / 2477 / 2477* |
| *IBM SCSI adapter, for comparison* | | *2041 / 2171 / 2089* |

INT 13h without DOS, Model 70, media handled in the FPGA, MB/s, release at once / 6 us:

| Block | Sequential read | Random read | Sequential write |
|---|---|---|---|
| 1 KB | 1.11 / 1.36 | 0.80 / 0.92 | 0.49 / 0.51 |
| 4 KB | 1.73 / 2.40 | 1.50 / 1.99 | 1.31 / 1.59 |
| 64 KB | 2.01 / 2.99 | 1.99 / 2.95 | 1.82 / 2.51 |

The bus, not the media, set the limit for large transfers: the flash card delivered 12
to 22 MB/s, depending on the design. Small ones are limited by the fixed cost of each
command, roughly 0.6 ms.

Reliability: 367 rounds of copying with 2,204 file comparisons on the Model 70, and
196 rounds on the 55 SX, without a difference.

## 12. A test list for a new implementation

In order: each stage finds bugs that are far harder to find in the next one.

### 12.1 Simulation, registers and protocol

- [ ] Reset values of every register; POS after channel reset.
- [ ] ID readable while disabled; nothing else answers.
- [ ] POS 2 and 3 read back as written, bit 3 of POS 3 included.
- [ ] No answer at the address that isn't selected; both addresses tried.
- [ ] Busy set in the next bus cycle after attention.
- [ ] Command full set in the next cycle after a command word.
- [ ] Two- and four-word blocks; 42xxh and 46xxh forms.
- [ ] Bad option bits, reserved length, unknown code, each reserved device.
- [ ] A host that reads all, some or none of the status block.
- [ ] Status bit 0 set with interrupts disabled; the line follows when they're enabled.
- [ ] Every row of the table in section 2.7.
- [ ] EOI, attention and first word in consecutive cycles.
- [ ] Reset by each of the three methods, in every state: idle, taking a block, waiting
      for data, in a read, in a write, with an interrupt waiting.
- [ ] Reset interrupt survives POS being written.
- [ ] Control = 02h, status bit 7 = 1; control = 00h, bit 7 = 0; no bus request.

### 12.2 Simulation, the bus

- [ ] Every timing at IBM's limits, not only typical ones.
- [ ] Random delays on each level shifter.
- [ ] DMA read and write, one word per grant and in bursts.
- [ ] `-PREEMPT` at every point of a burst; memory refresh every 15 us.
- [ ] `-TC` as early and as late as allowed, and in the middle of a burst.
- [ ] A second device competing, with higher and lower priority; fairness on and off.
- [ ] Arbitration again 30 ns after a transfer.
- [ ] Data lines: no conflicts on 8-bit reads.
- [ ] Break the design on purpose (ignore `-TC`, ignore `-PREEMPT`, over-long burst) and
      check that the tests notice.

### 12.3 Simulation, the whole system

- [ ] The complete start-up sequence of section 10.1, as a script.
- [ ] ABIOS's search and initialization, section 10.2, with its short timeouts.
- [ ] The diagnostics' 129 x 7 buffer rounds.
- [ ] 1, 2, 4, 127, 128 and 255 blocks; first and last block; past the end.
- [ ] Media errors: bad checksum, short block, slow, missing.
- [ ] A write's result only after the media has finished.
- [ ] 1,000 mixed commands with random gaps, data checked.

### 12.4 On a real machine

Use a machine and a disk image you can afford to lose, and keep a copy of the image.

1. [ ] **Electrical, no PS/2:** shorts, supplies, nothing driven while the card is
       disabled.
2. [ ] **ID:** start the PS/2; read 100h-103h in setup with DEBUG. Do it on a 16-bit
       and a 32-bit machine (bug 5).
3. [ ] **Configuration:** automatic configuration from the Reference Diskette; no 165
       error afterwards.
4. [ ] **Start-up test:** no 104xx errors; log the commands and compare them with
       section 10.1.
5. [ ] **DOS:** start it; two status reads per command; CHKDSK.
6. [ ] **Write:** copy files; switch off within a second of the last write; check the
       image on another computer.
7. [ ] **Copy test:** hours of copying and comparing, on both kinds of machine. Use
       data in which every position is different, so shifts show.
8. [ ] **Diagnostics:** the full disk test from the Reference Diskette.
9. [ ] **Soft and hard resets** from software (INT 13h AH=00h, 0Dh, 14h), 1,000 of each.
10. [ ] **Cold starts:** ten, with and without a second power source on the card.
11. [ ] **OS/2 1.x:** install and start. This tests what DOS doesn't.
12. [ ] **OS/2 2.x:** the same.
13. [ ] **Load:** disk and diskette, and disk and network, at once.
14. [ ] **Speed**, compared with section 11.4.

## 13. Open questions

### Never tested

| What | Why it matters |
|---|---|
| **DDFF in any form** | Everything about it here is from EA or the BIOS. Its real buffer code, and its answers to 06F0h, 06F1h, 06F2h and 06F4h, aren't known |
| The alternate address in use | ABIOS supports it; no real access seen |
| Two controllers in one machine | The BIOS uses one; which one it takes if both qualify wasn't traced |
| Two drives on one controller | Only DDFF allows it |
| OS/2 2.x, properly | Installed on the Model 70, but some starts fail, cause unknown. No log has been taken of a good or a bad start |
| Abort | ABIOS can send it; no log shows one |
| Programmed I/O and 8-bit data | IBM allows both |
| Format unit with periodic interrupts | Worked out from the BIOS only |
| Pacing (POS 3 bits 5-4) | Stored but never acted on; nothing complained |
| Other machines | Only a 55 SX and a Model 70. Models 50 Z and 80, and the ThinkPad 700C, weren't tried here |
| Machines that load their BIOS from disk (IML) | They may need command 1Ah and the reserved area |
| 55 SX diagnostics since bug 9 was fixed | Only the Model 70 was rerun |

### Not known

1. What does a real DBA-ESDI drive answer to the seek on device 1: error 13h, 03h or
   something else?
2. Is a real drive's reset status word still there after the EOI (section 3.6)?
3. When does a real drive clear "interrupt pending": at the interrupt status read, or at
   the EOI?
4. What does a real drive do with a block count of 0, and with a transfer that runs past
   the end?
5. Does POS 4 bit 0 really enable pacing?
6. Does a real drive hold back its DMA request until "data ready" has been read?
7. Is there any lower limit on how fast a reset may complete (section 8.3)?
8. When does busy clear after an attention error?

A real DBA-ESDI drive with working electronics, even one with failed mechanics, could
answer most of these with a small DOS program that writes the registers and records
what comes back.
