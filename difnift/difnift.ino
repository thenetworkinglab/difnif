// DifNif: the Teensy's firmware
//
// By Eric Schlaepfer (github.com/schlae/difnif), licensed under
// CERN-OHL-S-2.0 as that project's README says.
// Modified 2026 by thenetworkinglab: faster FPGA port, sector buffer and
// burst DMA, safer SD writes, status and error fixes, and diagnostics.
// Changes by date: CHANGELOG.md and the git history.

#include <SD.h>

// Firmware version: the release date plus a count of releases that day.
// Change it for each release and note the change in CHANGELOG.md.
#define FW_VERSION "v2026.12.06-1"


// Pin definitions
// Timing markers for a scope (fork): DEBUG_PIN (Teensy pin 0) is high from
// an ATN command until the host's EOI for it; DEBUG_PIN2 (pin 1) is high
// while the Teensy waits on the SD card.
#define DEBUG_PIN 0
#define DEBUG_PIN2 1
#define PIN_CLK 35
#define PIN_RD 36
#define PIN_WR 37
#define PIN_INT 29
#define ADDR0 10
#define ADDR1 12
#define ADDR2 11
#define ADDR3 13

#define DPORT_MASK (0xFFFF0000)

// Register definitions for Teensy interface
#define REG_TEST 0
#define REG_FLAGS 1
#define REG_ATN 2
#define REG_ISR 3
#define REG_CIFR 4
#define REG_SIFR 5
#define REG_DREG 6
#define REG_POS01 7
#define REG_POS23 8
#define REG_POS4 9
#define REG_VER_YEAR 10   // FPGA version, BCD: 2026
#define REG_VER_DATE 11   // 1118
#define REG_VER_COUNT 12  // 0001
#define REG_VARIANT 13    // 1 = make BOARD=ps2, 0 = ThinkPad build
#define REG_BUF 14        // sector buffer data (fork)
#define REG_CTRL 15       // bit 0: burst DMA allowed (fork, FPGA v2026.11.19-1 and later);
                          // bit 1 written as 1 drops an unread status word (v2026.11.21-1);
                          // bit 2: no DMA requests while an interrupt is pending (v2026.11.21-1)

// Bit definitions for REG_FLAGS
#define FLAG_ATN_FULL 0
#define FLAG_ISR_FULL 1
#define FLAG_CIFR_FULL 2
#define FLAG_SIFR_FULL 3
#define FLAG_HARD_RESET 4
#define FLAG_TREQ_SET 5
#define FLAG_CMD_PROG 6
#define FLAG_BUSY 7
#define FLAG_TREQ_STATE 8
#define FLAG_TRANSFER_16 9
#define FLAG_CLEAR_ALL 10
// Sector buffer (fork, FPGA v2026.11.18-3 and later; bits read 0 without it)
#define FLAG_BUF_MODE 11    // stored: buffer on
#define FLAG_BUF_DIR 12     // stored: 0 disk read, 1 disk write
#define FLAG_BUF_GO 13      // write 1: read, the sector is loaded; write, arm a half
#define FLAG_BUF_DONE 14    // write 1: write, the sector has been read out
#define FLAG_BUF_READY 13   // read: read, a half is free to fill; write, a full half is waiting
#define FLAG_BUF_CAN_ARM 14 // read: write, a half is free to arm
#define FLAG_BUF_IDLE 15    // read: nothing left for the host side

// Some ESDI-DBA values
#define DEV_CONTROLLER (0xE0)
#define DEV_DRIVE (0x00)

// ATN commands
#define ATN_COMMAND 0x1
#define ATN_EOI     0x2
#define ATN_ABORT   0x3
#define ATN_RESET   0x4

#define ATN_DEV_MASK 0xE0
#define ATN_CMD_MASK 0x0F

// ISR interrupt values
#define ISR_RESET_OK 0xEA
#define ISR_RESET_FAIL 0xFA
#define ISR_CMD_ERROR 0x0E
#define ISR_ATN_ERROR 0x0F
#define ISR_DATA_XFER_RDY 0x0B

// Command block values
#define CMD_NO_OPT_MASK (0xC0FF) // Page 29, ignores options field
#define CMD_CMD_MASK (0x001F)
#define CMD_DEV_MASK (0x00E0)

// Status block values
#define STAT_BLEN_MASK (0xFF00) // Page 50.
#define STAT_DEV_MASK (0x00E0)
#define STAT_CMD_MASK (0x001F)

// Pin definitions for 16-bit data port
const int portpin[] = {27, 26, 39, 38,
                        21, 20, 23, 22,
                        16, 17, 41, 40,
                        15, 14, 18, 19};

uint8_t oldint = 0; // only used in debug version of loop()

// Status and command block buffers
uint16_t status_block[8] = {0};
uint8_t status_count = 0;
uint8_t status_max = 0;
uint16_t cmd_block[8] = {0};
uint8_t cmd_count = 0;

// Data transfer buffer
uint8_t transfer_buffer[512];

// Teensy-FPGA port timing (fork). Every access used to hold RD or WR for
// 200 ns. The strobe now only has to be long enough for the FPGA's 50 MHz
// logic to see it (3+ clocks) and for read data to arrive (difbench reads
// correctly at 25 ns). But accesses that make the FPGA change a flag (writing
// FLAGS, ISR or SIFR; reading ATN or CIFR) take effect 40-80 ns later, after
// the FPGA's synchronizers. A flag poll sooner than that would see the old
// state: e.g. read the same command word twice, or overwrite a data or status
// word the host hasn't taken. The 200 ns strobes hid this; PORT_SETTLE_NS
// keeps the same distance after those accesses.
#define PORT_STROBE_NS 80
#define PORT_SETTLE_NS 120
#define BUF_GAP_NS 50       // WR low between sector buffer writes

// Read-ahead (fork): a multi-sector read fetches up to READ_AHEAD sectors from
// the SD card in one go instead of one 512-byte read and seek per sector.
// Any write empties it.
#define READ_AHEAD 32
uint8_t ra_buf[READ_AHEAD * 512];
uint32_t ra_first = 0;
uint32_t ra_count = 0;   // sectors in ra_buf; 0 = empty
uint16_t transfer_count = 0;
uint16_t transfer_index = 0;

#define TS_IDLE 0
#define TS_READ 1
#define TS_WRITE 2
uint8_t transfer_state = TS_IDLE;

// Interrupt state
#define PEND_INT 1
#define PEND_INT_RESET 2
uint8_t int_pending = 0;

// Status block fields
uint8_t sb_cmd_status = 0; // This is just ISR contents.
uint8_t sb_cmd_error = 0;
#define CMD_ERR_PARAM (0x1)
#define CMD_ERR_UNSUPP (0x3)
#define CMD_ERR_INVDEV (0x13)

uint8_t sb_dev_status = 0x19; // READY, SELECTED, cmd complete
uint8_t sb_dev_error = 0;
#define DEV_ERR_BADRBA (0x7)
#define DEV_ERR_NOTREADY (0x10)
uint8_t sb_por_error = 0;
uint8_t sb_test_error = 0;

// SD card stuff
SdFs sd;
FsFile file; 
bool has_sdcard;
uint32_t disk_size = 0; // In sectors/RBAs

uint32_t current_rba = 0;
uint32_t psu_rba_max = 0;
uint16_t diag_cmd[2]; // (fork) last Run Diagnostic Test word 1: drive, controller
uint32_t rba_transfer_count = 0;
bool no_disk_op = false;

// Benchmarking
elapsedMicros since_sd_op;
// (fork) Write timing, one line per write command: the time from the command
// to the end of the last sector's SD write, split into the SD card's writes,
// the end-of-command sync, reading sectors out of the FPGA, and the rest,
// which is mostly waiting for the host's data.
uint32_t w_sectors = 0;
uint32_t w_sd_us = 0;
uint32_t w_sync_us = 0;
uint32_t w_fpga_us = 0;
// (fork) Sync the SD card after telling the host a write is done, instead of
// before: the sync (about 0.8 ms) then overlaps the host handling the
// interrupt, and the host can't start another command until it's finished.
// The cost is a window of about 1 ms in which the host has been told the
// data is written but the card hasn't stored it. 'w' switches it.
bool sync_after_irq = true;
elapsedMicros since_dma_start;

bool debugpinstate = false;
void debugPulse()
{
  digitalWriteFast(DEBUG_PIN, !debugpinstate);
  debugpinstate = !debugpinstate;
  //delayMicroseconds(1);
  //digitalWriteFast(DEBUG_PIN, 0);
}

bool debugpinstate2 = false;
void debugPulse2()
{
  digitalWriteFast(DEBUG_PIN2, !debugpinstate2);
  debugpinstate2 = !debugpinstate2;
  //delayMicroseconds(1);
  //digitalWriteFast(DEBUG_PIN, 0);
}


// Set 16-bit data port direction
void setPortMode(uint8_t mode)
{
    // We are using GPIO6 pins 16 to 31.
    if (mode == OUTPUT) {
      GPIO6_GDIR |= DPORT_MASK; // Set bits to '1' for output
    } else if (mode == INPUT) {
      GPIO6_GDIR &= ~DPORT_MASK; // Clear bits to '0' for input
    }
}


// Read a value from the FPGA port
uint16_t portRead(uint8_t address)
{
    uint16_t ret;
    digitalWriteFast(ADDR0, address & 1);
    digitalWriteFast(ADDR1, (address >> 1) & 1);
    digitalWriteFast(ADDR2, (address >> 2) & 1);
    digitalWriteFast(ADDR3, (address >> 3) & 1);
    digitalWriteFast(PIN_RD, 1);
    // If I want to go faster than 200ns, I will need to make this a synchronous
    // interface using a clock coming out of the FPGA.
    delayNanoseconds(PORT_STROBE_NS); //ES was 3us, then 200 ns
    ret = GPIO6_PSR >> 16;
    // Grab port contents
    digitalWriteFast(PIN_RD, 0);
    if (address == REG_ATN || address == REG_CIFR) {
      delayNanoseconds(PORT_SETTLE_NS); // Let the "full" flag clear
    }
    return ret;
}


// Write a value to the FPGA port
void portWrite(uint8_t address, uint16_t data)
{
    digitalWriteFast(ADDR0, address & 1);
    digitalWriteFast(ADDR1, (address >> 1) & 1);
    digitalWriteFast(ADDR2, (address >> 2) & 1);
    digitalWriteFast(ADDR3, (address >> 3) & 1);
    setPortMode(OUTPUT);
    GPIO6_DR = (GPIO6_DR & 0xFFFF) | (data << 16);
    digitalWriteFast(PIN_WR, 1);
    delayNanoseconds(PORT_STROBE_NS); //ES was 3us, then 200 ns
    digitalWriteFast(PIN_WR, 0);
    setPortMode(INPUT);
    if (address == REG_FLAGS || address == REG_ISR || address == REG_SIFR) {
      delayNanoseconds(PORT_SETTLE_NS); // Let the flag it sets or clears change
    }
}


// Sector buffer (fork). With an FPGA that has it, sector reads and writes
// go through two one-sector halves in the FPGA, so the host's DMA doesn't
// wait for the Teensy on every word: the Teensy moves a whole sector at a
// time while the host works through the other half.
uint16_t flags_stored = 0;  // copy of the stored flag bits (see setFlag)
bool fpga_has_buf = false;  // found at startup
bool buf_enabled = true;    // 'b' on the serial port switches it off and on
bool use_buf = false;       // the current transfer uses it
bool buf_sector_pending = false;  // read: transfer_buffer holds a sector to load
uint32_t buf_to_arm = 0;    // write: sectors not yet armed

// Burst DMA (fork). With an FPGA that has it, the card holds the bus for
// several words per arbitration while the sector buffer is in use, instead
// of the planar arbitrating for every word. The FPGA does it all; the
// firmware only allows it, through register 15.
// (fork) Minimum time from receiving a command to "data transfer ready".
// A real drive needs milliseconds to seek and find the sector; with the
// SD card and read-ahead the DifNif can answer in 0.2 ms, and OS/2 1.1
// stopped at such a read. 'd' on the serial port changes it.
uint32_t dtr_min_us = 0;
elapsedMicros since_cmd;
uint8_t bsr_at_cmd = 0;     // (fork) host BSR read count when the command arrived

bool fpga_has_burst = false;  // found at startup
bool burst_enabled = true;    // 'B' on the serial port switches it off and on
bool fpga_has_gate = false;   // (fork) register 15 bit 2 reads back
bool gate_enabled = true;     // 'g' switches it off and on

// Does the FPGA have burst control? Older builds read 0 at register 15.
bool detectBurst()
{
  bool found;
  portWrite(REG_CTRL, 0x0001);
  found = (portRead(REG_CTRL) & 1) != 0;
  portWrite(REG_CTRL, 0x0000);
  return found;
}

// Register 15's stored bits: burst DMA (bit 0) and holding DMA requests
// while an interrupt is pending (bit 2)
uint16_t ctrlBits()
{
  return ((fpga_has_burst && burst_enabled) ? 0x0001 : 0x0000) |
         ((fpga_has_gate && gate_enabled) ? 0x0004 : 0x0000);
}

void applyBurst()
{
  portWrite(REG_CTRL, ctrlBits());
}

bool detectGate()
{
  bool found;
  portWrite(REG_CTRL, 0x0004);
  found = (portRead(REG_CTRL) & 0x0004) != 0;
  portWrite(REG_CTRL, 0x0000);
  return found;
}

// (fork) At an EOI the host has finished with the command, and IBM lets it
// skip the rest of the status block (DASD spec 3.3). Stop loading status
// words, and drop one still waiting in SIFR, so "status interface full"
// doesn't show at the next command: OS/2 1.1 hung on that. FPGAs before
// v2026.11.21-1 ignore bit 1.
void dropStatus(uint16_t f)
{
  if (fpga_has_burst) {
    // (fork) How the host waited during the command: a few BSR reads means
    // it used IRQ 14, many means it polled (FPGA v2026.11.21-1 and later;
    // the count wraps at 128)
    Serial.print("BSR reads during the command: ");
    Serial.println((uint8_t)((portRead(REG_CTRL) >> 9) - bsr_at_cmd) & 0x7F);
  }
  status_max = 0;
  if (fpga_has_burst && (f & _BV(FLAG_SIFR_FULL))) {
    portWrite(REG_CTRL, ctrlBits() | 0x0002);
    Serial.println("Dropped unread status.");
  }
}

// Does the FPGA have the buffer? Older builds read 0 in the mode bit.
bool detectBuffer()
{
  bool found;
  portWrite(REG_FLAGS, flags_stored | _BV(FLAG_BUSY) | _BV(FLAG_BUF_MODE));
  found = (portRead(REG_FLAGS) & _BV(FLAG_BUF_MODE)) != 0;
  portWrite(REG_FLAGS, flags_stored | _BV(FLAG_BUSY));
  return found;
}

// Empties the buffer and turns it on for a disk read (dir 0) or write (1)
void bufBegin(uint8_t dir)
{
  clearFlag(_BV(FLAG_BUF_MODE) | _BV(FLAG_BUF_DIR));
  setFlag(_BV(FLAG_BUF_MODE) | (dir ? _BV(FLAG_BUF_DIR) : 0));
  use_buf = true;
}

void bufEnd()
{
  clearFlag(_BV(FLAG_BUF_MODE) | _BV(FLAG_BUF_DIR));
  use_buf = false;
}

// Loads transfer_buffer into the buffer's free half. The FPGA takes each
// word while WR is high (it samples WR on its 50 MHz clock), and needs WR
// low for 40 ns or more between words.
void bufWriteSector()
{
  uint16_t i, d;
  digitalWriteFast(ADDR0, REG_BUF & 1);
  digitalWriteFast(ADDR1, (REG_BUF >> 1) & 1);
  digitalWriteFast(ADDR2, (REG_BUF >> 2) & 1);
  digitalWriteFast(ADDR3, (REG_BUF >> 3) & 1);
  setPortMode(OUTPUT);
  for (i = 0; i < 512; i += 2) {
    d = transfer_buffer[i] | (transfer_buffer[i + 1] << 8);
    GPIO6_DR = (GPIO6_DR & 0xFFFF) | ((uint32_t)d << 16);
    digitalWriteFast(PIN_WR, 1);
    delayNanoseconds(PORT_STROBE_NS);
    digitalWriteFast(PIN_WR, 0);
    delayNanoseconds(BUF_GAP_NS);
  }
  setPortMode(INPUT);
}

// Reads a full half into transfer_buffer. The FPGA moves on to the next word
// when RD falls and has it ready about 100 ns later.
void bufReadSector()
{
  uint16_t i, d;
  digitalWriteFast(ADDR0, REG_BUF & 1);
  digitalWriteFast(ADDR1, (REG_BUF >> 1) & 1);
  digitalWriteFast(ADDR2, (REG_BUF >> 2) & 1);
  digitalWriteFast(ADDR3, (REG_BUF >> 3) & 1);
  for (i = 0; i < 512; i += 2) {
    digitalWriteFast(PIN_RD, 1);
    delayNanoseconds(PORT_STROBE_NS);
    d = GPIO6_PSR >> 16;
    digitalWriteFast(PIN_RD, 0);
    delayNanoseconds(PORT_SETTLE_NS);
    transfer_buffer[i] = d & 0xFF;
    transfer_buffer[i + 1] = d >> 8;
  }
}

// (fork) Prints the transfer state and the flag register, to see where a
// stuck transfer is waiting: whether the host has read the interrupt status
// (ISR full clears when it does), and whether data is still waiting for it
// (TREQ, or the buffer not idle).
void printStuck(uint16_t f, uint32_t ms)
{
  if (ms) {
    Serial.print("Transfer waiting ");
    Serial.print(ms);
    Serial.print(" ms: ");
  }
  Serial.print("state ");
  Serial.print(transfer_state == TS_READ ? "read" : transfer_state == TS_WRITE ? "write" :
               transfer_state == TS_IDLE ? "idle" : "other");
  Serial.print(use_buf ? " (buffer)" : "");
  Serial.print(", RBA ");
  Serial.print(current_rba, HEX);
  Serial.print(", sectors left ");
  Serial.print(rba_transfer_count);
  Serial.print(", index ");
  Serial.print(transfer_index, HEX);
  Serial.print(", flags ");
  Serial.print(f, HEX);
  Serial.print(": ISR full ");
  Serial.print((f >> FLAG_ISR_FULL) & 1);
  Serial.print(", SIFR full ");
  Serial.print((f >> FLAG_SIFR_FULL) & 1);
  Serial.print(", busy ");
  Serial.print((f >> FLAG_BUSY) & 1);
  Serial.print(", TREQ ");
  Serial.print((f >> FLAG_TREQ_STATE) & 1);
  Serial.print(", 16-bit ");
  Serial.print((f >> FLAG_TRANSFER_16) & 1);
  if (f & _BV(FLAG_BUF_MODE)) {
    Serial.print(", buffer ready ");
    Serial.print((f >> FLAG_BUF_READY) & 1);
    Serial.print(" idle ");
    Serial.print((f >> FLAG_BUF_IDLE) & 1);
  }
  if (fpga_has_burst) {
    // FPGA v2026.11.21-1 and later: what the host is doing (register 15)
    uint16_t h = portRead(REG_CTRL);
    Serial.print("; host: BSR reads ");
    Serial.print(h >> 9);
    Serial.print(" (count, wraps at 128), IRQ 14 ");
    Serial.print((h >> 5) & 1);
    Serial.print(", BCR interrupt enable ");
    Serial.print((h >> 4) & 1);
    Serial.print(" DMA enable ");
    Serial.print((h >> 3) & 1);
    Serial.print(" (reset by -TC ");
    Serial.print((h >> 1) & 1);
    Serial.print("), card holds the bus ");
    Serial.print((h >> 7) & 1);
    Serial.print(", card requesting ");
    Serial.print((h >> 6) & 1);
    Serial.print(", card drives -PREEMPT ");
    Serial.print((h >> 8) & 1);
  }
  Serial.println();
}

// Prints the firmware and FPGA versions. FPGA builds from before the
// version registers read 0 there.
void printVersions()
{
  uint16_t year = portRead(REG_VER_YEAR);
  uint16_t date = portRead(REG_VER_DATE);
  uint16_t count = portRead(REG_VER_COUNT);
  uint16_t variant = portRead(REG_VARIANT);

  Serial.print("DifNif firmware " FW_VERSION ", FPGA ");
  if (year == 0) {
    Serial.println("has no version (an FPGA build from before v2026.11.18-1)");
    return;
  }
  // BCD prints as hex: 2026, 11, 18, 1
  Serial.print("v");
  print16hex(year);
  Serial.print(".");
  Serial.print(date >> 12, HEX);
  Serial.print((date >> 8) & 0xF, HEX);
  Serial.print(".");
  Serial.print((date >> 4) & 0xF, HEX);
  Serial.print(date & 0xF, HEX);
  Serial.print("-");
  Serial.print(count, HEX);
  if (variant == 1) {
    Serial.print(" (ps2)");
  } else if (variant == 0) {
    Serial.print(" (thinkpad)");
  } else {
    Serial.print(" (unknown build ");
    print16hex(variant);
    Serial.print(")");
  }
  if (fpga_has_buf) {
    Serial.print(buf_enabled ? ", sector buffer on" : ", sector buffer off");
  }
  Serial.print(", data-ready delay ");
  Serial.print(dtr_min_us);
  Serial.print(" us");
  if (fpga_has_gate) {
    Serial.print(gate_enabled ? ", DMA waits for the interrupt" : ", DMA doesn't wait for the interrupt");
  }
  if (fpga_has_burst) {
    Serial.print(burst_enabled ? ", burst DMA on" : ", burst DMA off");
    if (burst_enabled && !(fpga_has_buf && buf_enabled)) {
      Serial.print(" (needs the sector buffer)");
    }
  }
  Serial.println();
}


// Configure the device and print the menu options
void setup() {
  // put your setup code here, to run once:
  Serial.begin(115200);
  setPortMode(INPUT);
  pinMode(PIN_CLK, INPUT);
  pinMode(PIN_RD, OUTPUT);
  pinMode(PIN_WR, OUTPUT);
  pinMode(PIN_INT, INPUT);
  pinMode(ADDR0, OUTPUT);
  pinMode(ADDR1, OUTPUT);
  pinMode(ADDR2, OUTPUT);
  pinMode(ADDR3, OUTPUT);
  pinMode(DEBUG_PIN, OUTPUT);
  pinMode(DEBUG_PIN2, OUTPUT);

  fpga_has_buf = detectBuffer();
  fpga_has_burst = detectBurst();
  fpga_has_gate = detectGate();
  applyBurst();
  printVersions();

  if (!sd.begin(SdioConfig(FIFO_SDIO))) {
    Serial.println("No SD card found.");
    has_sdcard = false;
  }
  has_sdcard = true;

  Serial.println("Press 'f' for flag register contents.");
  Serial.println("Press 'F' to set flag register.");
  Serial.println("Press 'a' for ATN register contents.");
  Serial.println("Press 'i' to write to ISR and trig an interrupt.");
  Serial.println("Press 'c' to read Command Interface Reg.");
  Serial.println("Press 'C' for CIFR read loop test.");
  Serial.println("Press 'S' for SIFR write loop test.");
  Serial.println("Press 'A' for ATN read loop test.");
  Serial.println("Press 'I' for ISR write loop test.");
  Serial.println("Press '1' for Teensy-to-host loop test.");
  Serial.println("Press '2' for host-to-Teensy loop test.");
  Serial.println("Press 's' to write Status Interface Reg.");
  Serial.println("Hit 'q' to run the SD card filesystem test.");
  Serial.println("Press 'G' to run the main loop.");
  Serial.println("Press 'v' for the firmware and FPGA versions.");
  Serial.println("Press 'b' to switch the FPGA's sector buffer off or on.");
  Serial.println("Press 'B' to switch burst DMA off or on.");
  Serial.println("Press 'g' (while running) to switch DMA waiting for the interrupt off or on.");
  Serial.println("Press 'd' (while running) to change the data-ready delay.");
  Serial.println("Press 'w' (while running) to move the SD sync before or after a write's interrupt.");
}


// Sets up disk image file
int diskSetup() {
  uint64_t s;

  if (!has_sdcard) {
    return 1;
  }
  
  if (!file.open("disk0.img", O_RDWR)) {
    Serial.println("Can't open file.");
    return 1;
  }

  s = file.fileSize();

  if ((s % (512 * 2048)) != 0) {
    Serial.println("Warning: Image size not divisible by 1048576 (1MB), will be truncated.");
  }

  disk_size = (uint32_t)(s / 512 / 2048) * 2048; // Calculate number of RBAs in the image file

  if (disk_size > 0x1ff800) {
    Serial.println("Warning: Image size is > 1G (1023MB) and will be truncated.");
    disk_size = 0x1ff800;
  }

  if (s < 1) {
    Serial.println("Disk image is too small.");
    return 1;
  }

  Serial.print("Disk size (RBAs): ");
  Serial.println(disk_size, DEC);

  psu_rba_max = disk_size - 1; // Set pseudo RBA max to the disk size
  // FIXME: eventually store this value nonvolatile if directed to by the Set RBA Max command

  return 0;
}

int readDiskRBA(uint32_t rba)
{
  int ret;
  digitalWriteFast(DEBUG_PIN2, 1);
  ret = readDiskRBA2(rba);
  digitalWriteFast(DEBUG_PIN2, 0);
  return ret;
}

int readDiskRBA2(uint32_t rba)
{
  since_sd_op = 0;
  // ES testing, load all zeros for IML sectors!
  #if 0
  if (rba >= 0x3BD35 && rba <= 0x3BFFF) {
    memset(transfer_buffer, 0, 512);
    return 0;
  }
  #endif
  if (rba >= disk_size) {
    // Past the end of the image: as before, try it and report failure
    if (!file.seek((uint64_t)rba * 512)) {
      return 1;
    }
    if (!file.read(transfer_buffer, 512)) {
      return 1;
    }
    return 0;
  }
  if (ra_count == 0 || rba < ra_first || rba >= ra_first + ra_count) {
    // Fetch this sector and as many of the command's following ones as fit.
    // rba_transfer_count is the number of sectors left, including this one.
    uint32_t n = rba_transfer_count;
    if (n < 1) n = 1;
    if (n > READ_AHEAD) n = READ_AHEAD;
    if (n > disk_size - rba) n = disk_size - rba;
    ra_count = 0;
    if (!file.seek((uint64_t)rba * 512)) {
      return 1;
    }
    if (file.read(ra_buf, n * 512) != (int)(n * 512)) {
      return 1;
    }
    ra_first = rba;
    ra_count = n;
  }
  memcpy(transfer_buffer, ra_buf + (rba - ra_first) * 512, 512);
  Serial.print("rtime: ");
  Serial.println(since_sd_op);
  return 0;
}

int writeDiskRBA(uint32_t rba)
{
  int ret;
  uint32_t t = micros();
  digitalWriteFast(DEBUG_PIN2, 1);
  ret = writeDiskRBA2(rba);
  digitalWriteFast(DEBUG_PIN2, 0);
  w_sd_us += micros() - t;
  return ret;
}

int writeDiskRBA2(uint32_t rba)
{
  since_sd_op = 0;
  ra_count = 0; // The read-ahead copy may hold this sector
  // TODO: check against file size limit
  if (!file.seek((uint64_t)rba * 512)) {
    return 1;
  }
  if (!file.write(transfer_buffer, 512)) {
    return 1;
  }
  return 0;
}

// Finishes the SD card write (fork). In FIFO_SDIO mode the SD driver leaves
// each write open as a multi-sector write until the card is next accessed
// somewhere else, and the card may hold that last sector in its buffer. If
// the power goes first it's lost: this lost the last directory update before
// a PS/2 was switched off. syncDevice() ends the write and waits until the
// card has programmed it. Called once per write command, before the host is
// told the command is complete, so multi-sector writes still stream.
void commitWrites()
{
  since_sd_op = 0;
  digitalWriteFast(DEBUG_PIN2, 1);
  if (!sd.card()->syncDevice()) {
    Serial.println("SD card sync failed");
  }
  digitalWriteFast(DEBUG_PIN2, 0);
  w_sync_us += since_sd_op;
}

// (fork) Prints the write timing for the command just finished: total is the
// time from the command block to telling the host it's done, which includes
// the sync unless it comes afterwards (sync_after_irq).
void printWriteTime(uint32_t total, bool sync_in_total)
{
  uint32_t other = total - w_sd_us - w_fpga_us - (sync_in_total ? w_sync_us : 0);
  Serial.print("W ");
  Serial.print(w_sectors);
  Serial.print(" sectors, ");
  Serial.print(total);
  Serial.print(" us, ");
  Serial.print(total ? w_sectors * 500000UL / total : 0);
  Serial.print(" KB/s: SD ");
  Serial.print(w_sd_us);
  Serial.print(sync_in_total ? ", sync " : ", sync after ");
  Serial.print(w_sync_us);
  Serial.print(", FPGA ");
  Serial.print(w_fpga_us);
  Serial.print(", host and other ");
  Serial.println(other);
}

// Prints a 16-bit hex value to the USB console
void print16hex(uint16_t val)
{
    Serial.print(val >> 12, HEX);
    Serial.print((val >> 8) & 0xF, HEX);
    Serial.print((val >> 4) & 0xF, HEX);
    Serial.print(val & 0xF, HEX); 
}


// Reads a hex digit from the USB console
uint8_t readhex()
{
  char d;
  while(1) {
    if (Serial.available() > 0) {
      d = Serial.read();
      if ((d >= 0x30) && (d <= 0x39)) {
        return d - 0x30;
      }
      if ((d >= 0x41) && (d <= 0x46)) {
        return d + 0xA - 0x41;
      }
      if ((d >= 0x61) && (d <= 0x66)) {
        return d + 0xa - 0x61;
      }
    }
  }
}


// Reads 2 hex digits from the console
uint8_t read8()
{
  uint8_t d;
  d = readhex();
  Serial.print(d, HEX);
  d = (d << 4) | readhex();
  Serial.print(d & 0xF, HEX);
  return d;
}


// Reads 4 hex digits from the console
uint16_t read16()
{
  uint16_t d;
  d = readhex();
  Serial.print(d, HEX);
  d = (d << 4) | readhex();
  Serial.print(d & 0xF, HEX);
  d = (d << 4) | readhex();
  Serial.print(d & 0xF, HEX);
  d = (d << 4) | readhex();
  Serial.print(d & 0xF, HEX);
  return d;
}


// Checks first word of command block, returns length
uint8_t cmdBlockLen()
{
  uint16_t t = cmd_block[0] >> 14;
  if (t == 0) return 2;
  if (t == 1) return 4;
  // TODO: what if t is reserved?
  return 2;
}


// Loads the ISR with the code, updates the command status register
void doISR(uint16_t code)
{
  if ((code & 0xF) == ISR_DATA_XFER_RDY) {
    while (since_cmd < dtr_min_us) {
    }
  }
  sb_cmd_status = code & 0xF;
  portWrite(REG_ISR, code);
}


// Fills in basic info for the status block
void startStatusBlock(uint8_t len, uint8_t code)
{
  status_block[0] = (len << 8) | code;
  status_count = 0;
  status_max = len;
}


// Writes a word of the status block to the host
void loadStatusBlock()
{
  status_max--;
  portWrite(REG_SIFR, status_block[status_count]);
  Serial.print("SIFR: count ");
  #if 0
  debugPulse();
  #endif
  Serial.println(status_count);
  status_count++;
}


// Set up the first part of the status block (page 49)
void prepDefaultSB()
{
  startStatusBlock(7, cmd_block[0]);
  status_block[1] = (sb_cmd_status << 8) | sb_cmd_error; // command status, command error code
  status_block[2] = (sb_dev_status << 8) | sb_dev_error; // device status, device error code
  status_block[3] = 0x0000;
  status_block[4] = current_rba & 0xffff; 
  status_block[5] = current_rba >> 16; 
  status_block[6] = 0x0000;
}


// The flag register's writable bits (teensy.v): bits 6 (command in progress)
// and 10 (clear all) are stored; writing 1 to bit 5 sets the transfer request
// and writing 0 to bit 7 clears busy, as one-off actions; the other bits are
// status and ignore writes. Keeping a copy of the stored bits makes a flag
// change one write instead of a read and a write (fork).
#define FLAGS_STORED (_BV(FLAG_CMD_PROG) | _BV(FLAG_CLEAR_ALL) | _BV(FLAG_BUF_MODE) | _BV(FLAG_BUF_DIR))
#define FLAGS_STROBES (_BV(FLAG_TREQ_SET) | _BV(FLAG_BUF_GO) | _BV(FLAG_BUF_DONE))

// Sets a bit in the FPGA flag register
void setFlag(uint16_t flag)
{
  flags_stored |= flag & FLAGS_STORED;
  portWrite(REG_FLAGS, flags_stored | _BV(FLAG_BUSY) | (flag & FLAGS_STROBES));
}


// Clears a bit in the FPGA flag register
void clearFlag(uint16_t flag)
{
  flags_stored &= ~(flag & FLAGS_STORED);
  portWrite(REG_FLAGS, flags_stored | (_BV(FLAG_BUSY) & ~flag));
}


// Sets up a pending interrupt to the host
void pendInterrupt(uint8_t kind)
{
  int_pending = kind;
}


// Reset procedure, both hard and soft. Page 22.
void esdiReset()
{
  //
  // Do initialization tasks here
  //

  // Make sure all handshaking flags are cleared, and the buffer is off
  flags_stored &= ~(_BV(FLAG_BUF_MODE) | _BV(FLAG_BUF_DIR));
  use_buf = false;
  setFlag(_BV(FLAG_CLEAR_ALL));
  delayMicroseconds(10);
  Serial.print("in clear. flags: ");
  Serial.println(portRead(REG_FLAGS), HEX);
  clearFlag(_BV(FLAG_CLEAR_ALL));
  clearFlag(_BV(FLAG_CMD_PROG)); // Clear any commands in progress
  
  transfer_state = TS_IDLE;

  // Generate reset complete interrupt
  startStatusBlock(1, DEV_CONTROLLER); // Page 61: load status block data
  loadStatusBlock();
  doISR(ISR_RESET_OK); // Success. Failure is 0xFA
  pendInterrupt(PEND_INT_RESET);
}


// Processes a received command block (page 24)
void processCmdBlock()
{
  uint16_t i;
  uint16_t cmd_no_opt = cmd_block[0] & CMD_NO_OPT_MASK;
  since_cmd = 0;
  uint16_t hd = fpga_has_burst ? portRead(REG_CTRL) : 0;
  bsr_at_cmd = hd >> 9;
  Serial.print("CMD: ");
  Serial.print(cmd_block[0], HEX);
  if (fpga_has_burst) {
    // (fork) DMA state as the command starts: enabled, reset by -TC
    Serial.print(" (DMA enable ");
    Serial.print((hd >> 3) & 1);
    Serial.print(", reset by -TC ");
    Serial.print((hd >> 1) & 1);
    Serial.print(")");
  }
  Serial.println();

  // (fork) Each command starts with no command error. Eric's firmware never
  // cleared it, so after one rejected command every later status block,
  // including successful reads and writes, still reported "command not
  // supported".
  sb_cmd_error = 0;

  // (fork) Only device 0 (the drive) and 7 (the attachment) exist; 1-6 are
  // reserved (spec Figures 2 and 21). OS/2 probes for a second drive with a
  // seek to device 1. Answer as the spec defines: command block error, with
  // command error 13h, "invalid device number for the command" (Figure 52),
  // and a device status that is neither ready nor selected.
  uint8_t dev = cmd_block[0] & ATN_DEV_MASK;
  if (dev != DEV_DRIVE && dev != DEV_CONTROLLER) {
    Serial.print("No device ");
    Serial.println(dev >> 5);
    doISR(dev | ISR_CMD_ERROR);
    sb_cmd_error = CMD_ERR_INVDEV;
    prepDefaultSB();
    status_block[2] = 0x0000; // device status and error: not ready or selected
    status_block[4] = 0x0000; // no RBA processed
    status_block[5] = 0x0000;
    loadStatusBlock();
    clearFlag(_BV(FLAG_CMD_PROG));
    pendInterrupt(PEND_INT);
    return;
  }

  // After command, fill in the status block
  // then trigger a command complete interrupt

  switch (cmd_no_opt) {
    case 0x4001: // Read data (sector) page 41
      // TODO: Validate transfer count or trigger a command error
      // cmd_block[1] = number of RBAs to read
      // cmd_block[2] = low word RBA offset
      // cmd_block[3] = high word RBA offset
      current_rba = cmd_block[2] | cmd_block[3] << 16;
      rba_transfer_count = cmd_block[1];
      Serial.print("R");
//      Serial.print("Preparing to read sector ");
//      Serial.println(current_rba, DEC);
      status_max = 0; // No status data
      //for (i = 0; i < 512; i++) {
      //  transfer_buffer[i] = i & 0xFF;
      //}
      readDiskRBA(current_rba);
      since_dma_start = 0; // Benchmarking
      if (fpga_has_buf && buf_enabled) {
        bufBegin(0);
        buf_sector_pending = true;
      }
      doISR(DEV_DRIVE | ISR_DATA_XFER_RDY);
      transfer_state = TS_READ;
      transfer_count = 512; // Our buffer is just one sector to make things easy
      transfer_index = 0;
      no_disk_op = false;
      
      //Serial.print("ReadData: ");
      //Serial.println(transfer_count, DEC);
      // Do not pend interrupt since we do not expect EOI for this
      return;

    case 0x4002: // Write data (sector) page 48
    case 0x4004: // Write with verify (page 49)
      current_rba = cmd_block[2] | cmd_block[3] << 16;
      rba_transfer_count = cmd_block[1];
      w_sectors = rba_transfer_count;
      w_sd_us = w_sync_us = w_fpga_us = 0;
      Serial.print("Preparing to write sector ");
      Serial.println(current_rba, DEC);
      status_max = 0; // No status data
      // TODO: Validate RBA?
      if (fpga_has_buf && buf_enabled) {
        // Arm one half per sector, two at most to start with
        bufBegin(1);
        buf_to_arm = rba_transfer_count;
        for (i = 0; i < 2 && buf_to_arm > 0; i++) {
          setFlag(_BV(FLAG_BUF_GO));
          buf_to_arm--;
        }
      }
      doISR(DEV_DRIVE | ISR_DATA_XFER_RDY);
      if (!use_buf) {
        setFlag(_BV(FLAG_TREQ_SET));
      }
      transfer_state = TS_WRITE;
      transfer_count = 512; // Our buffer is just one sector to make things easy
      transfer_index = 0;
      no_disk_op = false;
      //Serial.print("WriteData: ");
      //Serial.println(transfer_count, DEC);
      // Do not pend interrupt since we do not expect EOI for this
      return;

    case 0x4003: // Read Verify (page 42)
      Serial.println("Read verify.");
      doISR(0x01);
      prepDefaultSB();
      // cmd_block[1] = number of blocks requested
      // cmd_block[2], cmd_block[3] = RBA, low and high
      break;

    case 0x4005: // Seek (page 44)
      Serial.println("SEEK COMMAND");
      doISR(0x01); // Command complete for drive
      prepDefaultSB();
      break;

    case 0x0006: // Park head
      Serial.println("Park head");
      doISR(0x01);
      prepDefaultSB();
      break;

    case (DEV_CONTROLLER | 0x7):
    case 0x7: // Get command complete status
      Serial.println("CmdComplete Status");
      portWrite(REG_ISR, 0x01); // Manually trigger ISR. Retain and send existing status block
      break;

    case (DEV_CONTROLLER | 0x8):
    case 0x8: // Get device status
      Serial.println("Get Device Status");
      startStatusBlock(3, cmd_block[0]);
      status_block[1] = 0x0000;
      status_block[2] = (sb_dev_status << 8) | sb_dev_error; // TODO: error codes depend on drive/controller
      doISR(0x01);
      break;

    case 0x9: // Get Configuration (Drive) (page 37, 55)
      Serial.println("Get config, drive");
      // FIXME: Check bit 11 (cmd_block[0] & _BV(11)) for 0=physical or 1=pseudo
      startStatusBlock(6, cmd_block[0]);
      if (cmd_block[0] & _BV(11)) { // bit 11, 1=pseudo RBA
        Serial.println("Pseudo");
        status_block[1] = 0x0200;
        status_block[2] = (psu_rba_max + 1) & 0xFFFF; // Low word number of RBAs
        status_block[3] = (psu_rba_max + 1) >> 16; // High word number of RBAs
        status_block[4] = disk_size / 2048; // Number of cylinders
        status_block[5] = (0x20 << 8) | 0x3f; // 32 sectors per track, 64 tracks per cylinder
      } else {
        // We don't need to do this, but we're just using the BIOS's default CHS mapping
        // to calculate the number of cylinders, tracks, and heads.
        status_block[1] = 0x200; // ZD bit clear
        status_block[2] = disk_size & 0xFFFF; // Low word number of RBAs
        status_block[3] = disk_size >> 16; // High word number of RBAs
        status_block[4] = disk_size / 2048; // Number of cylinders
        status_block[5] = (0x20 << 8) | 0x3f; // 32 sectors per track, 64 tracks per cylinder
      }
      doISR(0x01);
      break;

    case (DEV_CONTROLLER  | 0x9): // Get Configuration (controller) (page 37, 56)
      Serial.println("Get config, controller");
      doISR(DEV_CONTROLLER  | 0x1); // Command complete for controller
      startStatusBlock(6, cmd_block[0]);
      status_block[1] = 0x0000; // Reserved
      status_block[2] = 0x0001; // Firmware revision code, low word
      status_block[3] = 0x3101; // buf_size1, revision code high byte, buffer size code (256 words)
      // (fork) Keep 31h: the Reference Diskette's controller wrap test
      // (ESDI.DGS) reads it as the sector count (30h-35h = 32, 1, 2, 4, 8,
      // 16) to write and read back through the attachment buffer
      status_block[4] = 0x0000; // buf_size2
      status_block[5] = 0x0000; // Reserved
      break;

    case (DEV_CONTROLLER | 0xA): // Get POS information (page 39)
      Serial.println("Get POS info");
      doISR(DEV_CONTROLLER | 0x1);
      startStatusBlock(5, cmd_block[0]);
      i = portRead(REG_POS01);
      status_block[1] = (i >> 8) | (i << 8);
      i = portRead(REG_POS23);
      status_block[2] = (i >> 8) | (i << 8);
      i = portRead(REG_POS4);
      status_block[3] = (i << 8) | 0xFF;
      status_block[4] = 0xFFFF;
      break;

    //case 0x400B: // Translate RBA, seldom used, really only for low level format (page 47)

    case (DEV_CONTROLLER | 0x10): // Write attachment buffer (page 48)
      // cmd_block[1] = the block count, same for all data transfer commands
      status_max = 0; // No status block
      doISR(DEV_CONTROLLER | ISR_DATA_XFER_RDY);
      setFlag(_BV(FLAG_TREQ_SET)); // Tell host (initially) to send us data
      transfer_state = TS_WRITE;
      transfer_count = cmd_block[1] * 512;
      transfer_index = 0;
      no_disk_op = true; // Make sure we don't write this to the disk image
      rba_transfer_count = 1; // Just one
      // TODO: Validate transfer count or trigger a command error
      Serial.print("WriteAttachBuffer: ");
      Serial.println(transfer_count, DEC);
      // Do not pend interrupt since we do not expect EOI for this
      return;

    case (DEV_CONTROLLER | 0x11): // Read attachment buffer (page 41)
      status_max = 0; // No status block
      doISR(DEV_CONTROLLER | ISR_DATA_XFER_RDY);
      transfer_state = TS_READ;
      transfer_count = cmd_block[1] * 512;
      transfer_index = 0;
      no_disk_op = false; // Make sure we don't read this from the drive
      rba_transfer_count = 1; // We do not want to try to read the disk, just return the buffer.
      current_rba = 0;
      // TODO: Validate transfer count or trigger a command error
      Serial.print("ReadAttachBuffer: ");
      Serial.println(transfer_count, DEC);
      // Do not pend since we do not expect EOI for this
      return;

    case 0x0012: // Run diagnostic test (pages 43, 63-65)
    case (DEV_CONTROLLER | 0x0012):
      // (fork) Diag code in word 1: 1/2 retries off/on, 3-5 read/write,
      // seek and read verify tests, 6 self test (the controller's), 7/8
      // read-ahead off/on. None has anything to find here, so each passes;
      // 0 and codes above 8 are invalid. The Reference Diskette's controller
      // test sends this to the controller and then reads the controller's
      // diagnostic status block.
      if ((cmd_block[1] & 0xFF) == 0 || (cmd_block[1] & 0xFF) > 8) {
        doISR(dev | ISR_CMD_ERROR);
        sb_cmd_error = 0x01; // invalid parameter (page 52)
      } else {
        diag_cmd[dev ? 1 : 0] = cmd_block[1];
        doISR(dev | 0x01);
      }
      prepDefaultSB();
      break;

    case 0x0014: // Get Diagnostic Status Block (pages 37, 58)
    case (DEV_CONTROLLER | 0x0014):
      doISR(dev | 0x01); // Command complete. Page 25
      prepDefaultSB();
      status_block[3] = 0x0000; // power-on error code, test error code: none
      status_block[4] = diag_cmd[dev ? 1 : 0]; // last diagnostic run on this device
      status_block[5] = 0x0000; // Reserved
      status_block[6] = 0x0000; // Reserved
      break;

    case 0x0015: // Get Manufacturing Header (page 38)
      Serial.println("Preparing manufacturing header.");
      status_max = 0; // No status data

      // TODO: fill in manufacturing header (see page 72)
      strncpy((char *)transfer_buffer, "DEFECT", 6);
      transfer_buffer[6] = 0x0; transfer_buffer[7] = 0x0;
      transfer_buffer[8] = 0x0;
      transfer_buffer[9] = 0xff;
      //Drive bar code number
      //Drive manufacturing date
      //Use a blank defect map
      
      doISR(DEV_DRIVE | ISR_DATA_XFER_RDY);
      transfer_state = TS_READ;
      transfer_count = cmd_block[1] * 512;
      transfer_index = 0;
      // TODO: Validate transfer count or trigger a command error!
      Serial.print("ReadMfgHdr: ");
      Serial.println(transfer_count, DEC);
      // Do not pend interrupt since we do not expect EOI for this
      return;

    // case 0x0016: Format unit not supported
    // case 0x0017: Format prepare not supported
    
    case 0x401A: // Set Max RBA (page 44)
      Serial.print("Set RBA max to ");
      // Max RBA is in cmd_block[2] and cmd_block[3]
      psu_rba_max = (uint32_t)cmd_block[2] | ((uint32_t)cmd_block[3] << 16);
      Serial.println(psu_rba_max, HEX);
      // TODO: write this to a nonvolatile storage if cmd_block[1] == 1
      doISR(0x01); // Command complete for drive. Page 25
      prepDefaultSB();
      break;

    case 0x401B: // Set power saving mode (page 40) seems to be drive only.
      Serial.println("Set power saving mode.");
      // cmd_block[3] contains idle to standby timeout value. We don't care about that.
      doISR(0x01); // Command complete for drive. Page 25
      prepDefaultSB();
      break;

    case 0x001C:
    case (DEV_CONTROLLER | 0x001C): // Power conservation command (page 39)
      // cmd_block[1] contains the power mode requested. We don't care about that.
      doISR(dev | 0x01);
      prepDefaultSB();
      break;

    default:
      Serial.print("Unknown command ");
      Serial.println(cmd_no_opt, HEX);
      doISR((cmd_block[0] & ATN_DEV_MASK) | ISR_CMD_ERROR);
      sb_cmd_error = CMD_ERR_UNSUPP;
      prepDefaultSB();
      break;
  }

  loadStatusBlock(); // Load initial word of status block
  clearFlag(_BV(FLAG_CMD_PROG));
  pendInterrupt(PEND_INT);

}


// Issues an attention error
void atnError(uint8_t atn_cmd)
{
  doISR(ISR_ATN_ERROR | (atn_cmd & ATN_DEV_MASK));
  pendInterrupt(PEND_INT_RESET); // Clear busy bit when we get EOI.
}


// Processing loop for host register interface
void mainLoop() {
  uint16_t flags;
  uint8_t atn_cmd;
  uint16_t d;
  bool expect_cb = false;
  bool reset_pending = false;
  bool hard_reset = false;
  uint16_t serial_poll = 0;
  // (fork) Stuck-transfer diagnostic: see printStuck()
  uint8_t last_state = TS_IDLE;
  uint16_t last_index = 0;
  uint16_t last_flags = 0;
  elapsedMillis since_progress;
  uint8_t stuck_shown = 0;   // lines printed for this stall

  diskSetup();
  
  while (1) {
    // Serial commands while running: 'f' prints the flag register (any
    // time); between transfers, 'v' prints the versions, 'b' switches the
    // sector buffer and 'B' burst DMA off and on. Checked only every 65536
    // passes (a few ms), to stay out of the way of the host.
    if (++serial_poll == 0 && Serial.available() > 0) {
      int c = Serial.read();
      if (c == 'f') {
        printStuck(portRead(REG_FLAGS), 0);
      } else if (transfer_state != TS_IDLE) {
        Serial.println("(only 'f' works during a transfer)");
      } else if (c == 'v') {
        printVersions();
      } else if (c == 'b' && fpga_has_buf) {
        buf_enabled = !buf_enabled;
        Serial.println(buf_enabled ? "Sector buffer on." : "Sector buffer off.");
      } else if (c == 'B' && fpga_has_burst) {
        burst_enabled = !burst_enabled;
        applyBurst();
        Serial.println(burst_enabled ? "Burst DMA on." : "Burst DMA off.");
      } else if (c == 'g' && fpga_has_gate) {
        gate_enabled = !gate_enabled;
        applyBurst();
        Serial.println(gate_enabled ? "DMA waits for the interrupt to be read." : "DMA doesn't wait for the interrupt.");
      } else if (c == 'd') {
        // Data-ready delay: 0, 0.5, 1, 2, 5 ms, then round again
        dtr_min_us = dtr_min_us == 0 ? 500 : dtr_min_us == 500 ? 1000 : dtr_min_us == 1000 ? 2000 :
                     dtr_min_us == 2000 ? 5000 : 0;
        Serial.print("Data-ready delay ");
        Serial.print(dtr_min_us);
        Serial.println(" us.");
      } else if (c == 'w') {
        sync_after_irq = !sync_after_irq;
        Serial.println(sync_after_irq ? "SD sync after the write's interrupt." :
                                        "SD sync before the write's interrupt.");
      }
    }

    flags = portRead(REG_FLAGS);

    // (fork) A transfer that makes no progress prints the flags at 2, 4 and 6 s
    if (transfer_state != last_state || transfer_index != last_index || flags != last_flags) {
      last_state = transfer_state;
      last_index = transfer_index;
      last_flags = flags;
      since_progress = 0;
      stuck_shown = 0;
    } else if (transfer_state != TS_IDLE && stuck_shown < 3 &&
               since_progress > 2000 * (stuck_shown + 1)) {
      // Three lines, 2 s apart, to show whether the host is still polling
      stuck_shown++;
      printStuck(flags, since_progress);
    }

    // Hard reset bit has been set, we should check to see if we've exited it or
    // just skip all processing if we stay in hard reset.
    if (flags & _BV(FLAG_HARD_RESET)) {
      hard_reset = true;
      continue;
    } else if (hard_reset) {
      hard_reset = false;
      reset_pending = false; // Just in case
      Serial.println("Hard reset.");
      printVersions();
      // (fork) The Teensy stays powered from USB while the PS/2 is off, so
      // if the card wasn't there when it started, try again at each power-on
      if (!file.isOpen()) {
        Serial.println("Disk image not open: trying the SD card again.");
        if (sd.begin(SdioConfig(FIFO_SDIO))) {
          diskSetup();
        } else {
          Serial.println("No SD card found.");
        }
      }
      expect_cb = false;
      esdiReset();
    }

    // Soft reset must wait for any write transfers to complete.
    // TODO: ensure that any disk image file writes also happen!
    if (reset_pending && (transfer_state != TS_WRITE)) {
      reset_pending = false;
      expect_cb = false;
      esdiReset();
    }

    // Host has read status block word and we have more to
    // push out
    if (status_max > 0 && !(flags & _BV(FLAG_SIFR_FULL))) {
      loadStatusBlock();
    }

    if (transfer_state == TS_READ && use_buf) {
      if (buf_sector_pending) {
        if (flags & _BV(FLAG_BUF_READY)) { // A half is free: load the sector
          bufWriteSector();
          setFlag(_BV(FLAG_BUF_GO));
          buf_sector_pending = false;
          rba_transfer_count--;
          if (rba_transfer_count > 0) {
            current_rba++;
            readDiskRBA(current_rba);
            buf_sector_pending = true;
          }
        }
      } else if (flags & _BV(FLAG_BUF_IDLE)) { // The host has taken it all
        bufEnd();
        transfer_state = TS_IDLE;
        Serial.print("tdma: ");
        Serial.println(since_dma_start);
        sb_cmd_status = 1;
        prepDefaultSB();
        status_block[3] = 0x0000; // Words left to be processed
        status_block[4] = current_rba & 0xffff; // last RBA processed (low)
        status_block[5] = current_rba >> 16; // last RBA processed (high)
        status_block[6] = 0x0000; // Number of blocks required to recover error
        loadStatusBlock();
        doISR((cmd_block[0] & ATN_DEV_MASK) | 0x1); // Command complete
        pendInterrupt(PEND_INT);
      }
    } else if (transfer_state == TS_READ) {
      if (!(flags & _BV(FLAG_TREQ_STATE))) { // Nothing in data buffer
        if (transfer_index < transfer_count) {
          //Serial.print("bei: ");
         //Serial.println(transfer_index, HEX);
          d = transfer_buffer[transfer_index] | (transfer_buffer[transfer_index + 1] << 8);
          transfer_index += 2;
          portWrite(REG_DREG, d);
          setFlag(_BV(FLAG_TREQ_SET)); // Tell host there is data
        } else {
          Serial.print("Done with read data transfer. Last index ");
          Serial.println(transfer_index, HEX);
          rba_transfer_count--;
          // Any more sectors to read?

          if (rba_transfer_count > 0) {
            current_rba++;
            if (!no_disk_op) {
              //Serial.print("Preparing to read sector ");
              //Serial.println(current_rba, DEC);
              readDiskRBA(current_rba);
            }
            since_dma_start = 0;
            transfer_count = 512;
            transfer_index = 0; // Continue in read state at start of buffer
          } else {
            transfer_state = TS_IDLE;
            Serial.print("tdma: ");
            Serial.println(since_dma_start);
            sb_cmd_status = 1;
            prepDefaultSB();
            status_block[3] = 0x0000; // Words left to be processed
            status_block[4] = current_rba & 0xffff; // last RBA processed (low)
            status_block[5] = current_rba >> 16; // last RBA processed (high)
            status_block[6] = 0x0000; // Number of blocks required to recover error
            loadStatusBlock();
            Serial.println(".");
            doISR((cmd_block[0] & ATN_DEV_MASK) | 0x1); // Command complete
            pendInterrupt(PEND_INT);
          }
        }
      }
    }

    if (transfer_state == TS_WRITE && use_buf) {
      if (flags & _BV(FLAG_BUF_READY)) { // A full half: write it to the card
        uint32_t t = micros();
        bufReadSector();
        setFlag(_BV(FLAG_BUF_DONE));
        if (buf_to_arm > 0) {
          setFlag(_BV(FLAG_BUF_GO)); // The half just freed takes a later sector
          buf_to_arm--;
        }
        w_fpga_us += micros() - t;
        if (!no_disk_op) {
          writeDiskRBA(current_rba);
        }
        rba_transfer_count--;
        if (rba_transfer_count > 0) {
          current_rba++;
        } else {
          bool sync_first = !sync_after_irq || no_disk_op;
          if (sync_first) {
            commitWrites(); // On the card before the host hears it's done
          }
          uint32_t w_total = since_cmd;
          bufEnd();
          transfer_state = TS_IDLE;
          sb_cmd_status = 1;
          prepDefaultSB();
          status_block[3] = 0x0000; // Words left to be processed
          status_block[4] = 0x0000; // TODO: last RBA processed (low)
          status_block[5] = 0x0000; // last RBA processed (high)
          status_block[6] = 0x0000; // Number of blocks required to recover error
          loadStatusBlock();
          doISR((cmd_block[0] & ATN_DEV_MASK) | 0x1); // Command complete
          pendInterrupt(PEND_INT);
          if (!sync_first) {
            commitWrites(); // While the host handles the interrupt
          }
          if (!no_disk_op) printWriteTime(w_total, sync_first);
        }
      }
    } else if (transfer_state == TS_WRITE) {
      if (!(flags & _BV(FLAG_TREQ_STATE))) { // Host sent us data
        d = portRead(REG_DREG);
        if (transfer_index == 0) {
          Serial.println(d, HEX);
        }
        // FIXME: handle 8 or 16 bit transfers
        //Serial.print("being written at index: ");
        //Serial.print(transfer_index, HEX);
        //Serial.print("data: ");
        //Serial.println(d, HEX);
        transfer_buffer[transfer_index] = d & 0xFF;
        transfer_index++;
        transfer_buffer[transfer_index] = d >> 8;
        transfer_index++;
        if (transfer_index < transfer_count) {
          setFlag(_BV(FLAG_TREQ_SET)); // Ready for more data
        } else {
          Serial.print("Done with write data transfer. Last index ");
          Serial.print(transfer_index, HEX);
          Serial.print(" data: ");
          Serial.println(d, HEX);
          if (!no_disk_op) {
            Serial.print("Writing sector ");
            Serial.println(current_rba, DEC);
            writeDiskRBA(current_rba);
          }
          rba_transfer_count--;

          if (rba_transfer_count > 0) {
            current_rba++;
            Serial.println("Preparing to transfer next sector for write");
            transfer_count = 512;
            transfer_index = 0;
            setFlag(_BV(FLAG_TREQ_SET)); // Start the transfer
          } else {
            bool sync_first = !sync_after_irq || no_disk_op;
            if (sync_first) {
              commitWrites(); // On the card before the host hears it's done
            }
            uint32_t w_total = since_cmd;
            transfer_state = TS_IDLE;
            sb_cmd_status = 1;
            
            prepDefaultSB();
            status_block[3] = 0x0000; // Words left to be processed
            status_block[4] = 0x0000; // TODO: last RBA processed (low)
            status_block[5] = 0x0000; // last RBA processed (high)
            status_block[6] = 0x0000; // Number of blocks required to recover error
            loadStatusBlock();
  
            doISR((cmd_block[0] & ATN_DEV_MASK) | 0x1); // Command complete
            pendInterrupt(PEND_INT);
            if (!sync_first) {
              commitWrites(); // While the host handles the interrupt
            }
            if (!no_disk_op) printWriteTime(w_total, sync_first);
          }          
        }
      }
    }

    // We have command block words coming in from the host.
    if (expect_cb && (flags & _BV(FLAG_CIFR_FULL))) {
      cmd_block[cmd_count] = portRead(REG_CIFR);

      
      // ES testing, add GPIO toggling here
      #if 0
      if ((cmd_block[cmd_count] == 0x6) && (cmd_count == 0)) {
        debugPulse();
      }
      #endif
      
      Serial.print("Got cmd block byte: ");
      Serial.print(cmd_count);
      Serial.print(" - ");
      Serial.println(cmd_block[cmd_count], HEX);
      cmd_count++;
      if ((cmd_count > 1) && (cmd_count == cmdBlockLen())) {
        // Pg 14: [busy] is cleared upon completion of the command block transfer...
        clearFlag(_BV(FLAG_BUSY));
        // Pg 14: This bit is set when all words of the command block have been received.
        setFlag(_BV(FLAG_CMD_PROG));

        // Now process the command itself.
        processCmdBlock();
        expect_cb = false;
      }
    }

    // We have a waiting ATN command from the host.
    if (flags & _BV(FLAG_ATN_FULL)) {
      atn_cmd = portRead(REG_ATN);
      Serial.print("ATN recieved: ");
      Serial.println(atn_cmd, HEX);

      switch(atn_cmd & ATN_CMD_MASK) {
        case ATN_EOI: 
          // FIXME, check Device Select bits
          // since technically we can have an interrupt pending
          // from both the controller and the drive at the same time.
          // Check if we have a pending interrupt
          digitalWriteFast(DEBUG_PIN, 0); // End of the command marker (fork)
          // (fork) Before clearing busy: empty the command interface (Eric's
          // read, which used to come last) and drop unread status. Once busy
          // clears, the host can write its next command's first word at once,
          // and a read after that threw the word away. Found in simulation of
          // the FPGA-only build at the Model 70's limit timing; here the log
          // line before the read made the window several microseconds.
          portRead(REG_CIFR); // Ensure interface is empty
          if (int_pending != 0) {
            dropStatus(flags);
          }
          if (int_pending == PEND_INT_RESET) {
            int_pending = 0;
            // Reset interrupt clears the busy flag (Page 23)
            clearFlag(_BV(FLAG_CMD_PROG));
            clearFlag(_BV(FLAG_BUSY));
            Serial.println("Cleared pending reset int.");
          } else if (int_pending != 0) {
            int_pending = 0;
            clearFlag(_BV(FLAG_CMD_PROG));
            clearFlag(_BV(FLAG_BUSY)); // FIXME: may not want to clear busy flag here?
            Serial.println("Cleared some other int.");
          } else {
            // FIXME: Sometimes we get an extra EOI. Mailbox problem?
            // ES testing (off: the pins are timing markers now)
            #if 0
            debugPulse();
            #endif
            Serial.print("EOI but int_pending is ");
            Serial.println(int_pending, DEC);
            int_pending = 0;
            clearFlag(_BV(FLAG_CMD_PROG));
            clearFlag(_BV(FLAG_BUSY));
          }
          break;
        case ATN_RESET:
          if ((atn_cmd & ATN_DEV_MASK) == 0xE0) {
            setFlag(_BV(FLAG_BUSY));
            Serial.println("Soft reset pending.");
            reset_pending = true;
          } else {
            atnError(atn_cmd);
          }
          break;
        case ATN_COMMAND:
          digitalWriteFast(DEBUG_PIN, 1); // Command marker (fork)
          // Expect to receive command blocks
          Serial.println("Set busy");
          //This doesn't seem to work if the first command word comes in very quick after the ATN...
          //portRead(REG_CIFR); // Ensure interface is empty
          expect_cb = true;
          cmd_count = 0;
          break;
        case ATN_ABORT:
          // TODO: Process abort command
          break;
        default:
          Serial.println("Invalid command.");
          atnError(atn_cmd);
          break;
      }
    }
    
  }
}


// Tests the ATN register mailboxes
void ATNTestLoop()
{
  uint16_t flags;
  uint8_t d = 0;
  uint8_t d2 = 0;;
  Serial.println("Begin.");
  clearFlag(_BV(FLAG_BUSY));
  while (1) {
    flags = portRead(REG_FLAGS);
    if (flags & _BV(FLAG_ATN_FULL)) {
      d = portRead(REG_ATN);
      if (d != d2 + 1) {
        Serial.print("Skipped from ");
        Serial.print(d2, DEC);
        Serial.print(" to ");
        Serial.println(d, DEC);
      }
      d2 = d;
      clearFlag(_BV(FLAG_BUSY));
    }
  }
  Serial.println("???");
}


// Tests the ISR register mailboxes
void ISRTestLoop()
{
  uint16_t flags;
  uint8_t d = 0;
  while(1) {
    flags = portRead(REG_FLAGS);
    if (!(flags & _BV(FLAG_ISR_FULL))) { // Not full
      portWrite(REG_ISR, d++);
    }
  }  
}


// Tests the Status Interface Register mailboxes
void SIFRTestLoop()
{
  uint16_t flags, d = 0;
  while(1) {
    flags = portRead(REG_FLAGS);
    if (!(flags & _BV(FLAG_SIFR_FULL))) { // Not full
      portWrite(REG_SIFR, d++);
    }
  }
}


// Tests the data register (to host)
void DREGToHostTestLoop()
{
  uint16_t flags, d = 0;
  while(1) {
    flags = portRead(REG_FLAGS);
    if (!(flags & _BV(FLAG_TREQ_STATE))) { // Nothing in data buffer
      portWrite(REG_DREG, d++);
      setFlag(_BV(FLAG_TREQ_SET)); // Tell host there is data
    }
  }
}


// Tests the data register (from host)
void DREGFromHostTestLoop()
{
  uint16_t flags, d, d2 = 0;
  setFlag(_BV(FLAG_TREQ_SET)); // Tell host (initially) to send us data
  while(1) {
    flags = portRead(REG_FLAGS);
    if (!(flags & _BV(FLAG_TREQ_STATE))) { // Host sent us data
      d = portRead(REG_DREG);
      if (d != d2 + 1) {
        Serial.print("Skipped from ");
        Serial.print(d2, DEC);
        Serial.print(" to ");
        Serial.println(d, DEC);
        Serial.println(flags, HEX);
      }
      d2 = d;
      setFlag(_BV(FLAG_TREQ_SET)); // Ready for more data
    }
  }
}


// Tests the Command Interface Register mailboxes
void CIFRTestLoop()
{
  uint16_t flags;
  uint16_t d = 0;
  uint16_t d2 = 0;
  
  while(1) {
    #if 1
    flags = portRead(REG_FLAGS);
    if (flags & _BV(FLAG_CIFR_FULL)) {
      //delay(5);
      d = portRead(REG_CIFR);

      if (d != d2 + 1) {
        Serial.print("Skipped from ");
        Serial.print(d2, DEC);
        Serial.print(" to ");
        Serial.println(d, DEC);
      }
      d2 = d;
    }
    #else
    d = portRead(REG_CIFR);
    if (d != d2) {
      if (d != d2 + 1) {
        Serial.print("Skipped from ");
        Serial.print(d2, DEC);
        Serial.print(" to ");
        Serial.println(d, DEC);
      }
      d2 = d;
    }
    //Serial.print(portRead(REG_CIFR), HEX);
    //Serial.print(" ");
    //if (c++ > 25) {
    //  c = 0;
    //  Serial.println();
    //}
    #endif
  }
}


void sdTest() {
  bool ret = false;
  unsigned char buf[256] = {0};

  if (!file.open("test.txt", O_RDWR)) {
    Serial.println("Can't open file.");
  }

  Serial.print("File size: ");
  Serial.println(file.fileSize(), DEC);
  
  if (!file.read(buf, 20)) {
    Serial.println("Can't read file.");
  }
  Serial.println((char *)buf);
  file.seek(5);
  file.write("ABCD", 4);
  //file.read(buf, 5);
  file.seek(0);
  file.read(buf, 20);
  Serial.println((char *)buf);
  file.close();
  
}

// Main loop.
void loop() {
  uint16_t d, i;
  uint8_t cmd, t;
  // put your main code here, to run repeatedly:
  // Comment out the following two lines for debugging
  esdiReset();
  mainLoop();

  // FIXME: make it an interrupt?
  t = digitalReadFast(PIN_INT);
  if (t != oldint) {
    oldint = t;
    if (t == 1) {
      Serial.println("Interrupt asserted.");
    }
    if (t == 0) {
      Serial.println("Interrupt deasserted.");
    }
  }

  if (Serial.available() > 0) {
    cmd = Serial.read();
    if (cmd == 'F') {
      Serial.print("Enter data for flags: ");
      d = read8();
      portWrite(REG_FLAGS, d);
      flags_stored = d & FLAGS_STORED;
      Serial.println();
    }
    if (cmd == 'f') {
      d = portRead(REG_FLAGS);
      Serial.print("Flag reg: ");
      Serial.println(d, HEX);
    }
    if (cmd == 'a') {
      i = portRead(REG_ATN);
      Serial.print("ATN reg: ");
      Serial.println(i & 0xFF, HEX);
    }
    if (cmd == 'i') {
      Serial.print("Enter data for ISR: ");
      d = read8();
      portWrite(REG_ISR, d);
      Serial.println();
    }
    if (cmd == 'c') {
      i = portRead(REG_CIFR);
      Serial.print("CIFR reg: ");
      print16hex(i);
      Serial.println();
    }
    if (cmd == 'C') {
      Serial.println("CIFR test loop.");
      CIFRTestLoop();
    }
    if (cmd == 'S') {
      Serial.println("SIFR test loop.");
      SIFRTestLoop();
    }
    if (cmd == 'A') {
      Serial.println("ATN test loop.");
      ATNTestLoop();
    }
    if (cmd == 'I') {
      Serial.println("ISR test loop.");
      ISRTestLoop();
    }
    if (cmd == '1') {
      Serial.println("Teensy -> DREG -> host");
      DREGToHostTestLoop();
    }
    if (cmd == '2') {
      Serial.println("Teensy <- DREG <- host");
      DREGFromHostTestLoop();
    }
    if (cmd == 's') {
      Serial.print("Enter data for SIFR: ");
      d = read16();
      portWrite(REG_SIFR, d);
      Serial.println();
    }
    if (cmd == 'q') {
      Serial.println("Starting SD card test.");
      sdTest();
    }
    if (cmd == 'v') {
      printVersions();
    }
    if (cmd == 'B' && fpga_has_burst) {
      burst_enabled = !burst_enabled;
      applyBurst();
      Serial.println(burst_enabled ? "Burst DMA on." : "Burst DMA off.");
    }
    if (cmd == 'G') {
      Serial.println("Starting main loop.");
      esdiReset();
      mainLoop();
    }
  }
}
