// SPDX-License-Identifier: BSD-3-Clause
// Experimental MNENG3 / 4 MiB bring-up. No boot ROM or host firmware patches.
#include "emu.h"
#include "decserver90tl_trace.h"
#include "cpu/m68000/fscpu32.h"
#include "machine/am79c90.h"
#include "machine/mc68681.h"
#include "decserver90tl_nvram.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <deque>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <sstream>

class ds90_cpu_device : public fscpu32_device
{
public:
	ds90_cpu_device(const machine_config &config, const char *tag, device_t *owner, u32 clock);
protected:
	void device_start() override
	{
		fscpu32_device::device_start();
		const char *assist = std::getenv("DS90_ROM_ALIGNMENT_ASSIST");
		m_alignment_assist = assist && std::string_view(assist) == "1";
		const char *wait = std::getenv("DS90_RAM_WAIT_CYCLES");
		m_ram_wait_cycles = wait ? std::clamp(std::atoi(wait), 0, 16) : 0;
		const char *delay = std::getenv("DS90_DELAY_ACCEL");
		m_delay_acceleration = !delay || std::string_view(delay) != "0";
		DS90_TRACE("DS90 CPU rom_alignment_assist=%u ram_wait_cycles=%u delay_acceleration=%u\n",
			unsigned(m_alignment_assist), m_ram_wait_cycles, unsigned(m_delay_acceleration));
		// Match pinned init_cpu_fscpu32()/init16 directly: retain the opcode
		// cache and data-space accessors without a nested std::function call.
		m_readimm16 = [this](offs_t address) -> u16 {
			if (m_delay_acceleration && address == delay_pc) accelerate_programming_delay();
			ram_wait(address, 1);
			return m_oprogram16.read_word(address);
		};
		m_read8 = [this](offs_t address) -> u8 {
			ram_wait(address, 1);
			return m_program16.read_byte(address);
		};
		m_read16 = [this](offs_t address) -> u16 {
			ram_wait(address, (address & 1) ? 2 : 1);
			if (alignment(address, "read16")) return m_program16.read_word_unaligned(address);
			return m_program16.read_word(address);
		};
		m_read32 = [this](offs_t address) -> u32 {
			ram_wait(address, (address & 1) ? 3 : 2);
			if (ds90_trace_enabled() && address == 0x079ab718 && m_pc == 0x07941626)
			{
				const u32 remaining = state_int(M68K_D1);
				if (remaining == 0x707) m_idle_first_cycle = total_cycles();
				if (remaining == 1)
					DS90_TRACE("DS90 IDLE-BUDGET cycles=%llu cpu_hz=%u elapsed_us=%.3f\n",
						static_cast<unsigned long long>(total_cycles() - m_idle_first_cycle), clock(),
						1e6 * double(total_cycles() - m_idle_first_cycle) / clock());
			}
			if (alignment(address, "read32")) return m_program16.read_dword_unaligned(address);
			return m_program16.read_dword(address);
		};
		m_write16 = [this](offs_t address, u16 data) {
			ram_wait(address, (address & 1) ? 2 : 1);
			if (alignment(address, "write16")) m_program16.write_word_unaligned(address, data);
			else m_program16.write_word(address, data);
		};
		m_write32 = [this](offs_t address, u32 data) {
			ram_wait(address, (address & 1) ? 3 : 2);
			if (alignment(address, "write32")) m_program16.write_dword_unaligned(address, data);
			else m_program16.write_dword(address, data);
		};
		m_write8 = [this](offs_t address, u8 data) {
			ram_wait(address, 1);
			m_program16.write_word(address & ~1, data | (data << 8), address & 1 ? 0x00ff : 0xff00);
		};
	}
private:
	static constexpr u32 delay_pc = 0x07940c2c;
	void accelerate_programming_delay()
	{
		// Only batch the steady-state opcode fetch of MNENG3's DBRA D4,-2.
		// Prefetching also calls m_readimm16: m_pc and m_pref_addr distinguish
		// that from fetching an opcode. A preceding taken DBRA leaves its
		// prefetch at PC+4. Never batch an exit iteration, exception or trace.
		if (m_pc != delay_pc || m_pref_addr != delay_pc + 4 || m_stopped
			|| m_reset_cycles || m_address_error || m_mmu_tmp_buserror_occurred
			|| m_nmi_pending || m_int_level > m_int_mask
			|| m_t1_flag || m_t0_flag || m_tracing || machine().debug_flags)
			return;
		if (m_oprogram16.read_word(delay_pc) != 0x51cc
			|| m_oprogram16.read_word(delay_pc + 2) != 0xfffe)
			return;
		const unsigned counter = m_dar[4] & 0xffff;
		if (!counter || counter > 0x960 || m_icount <= 1) return;
		// Pinned Musashi: a taken iteration fetches PC, PC+2 and PC+4,
		// then branches back. All three fetches are in external RAM. Use
		// the CPU's cycle table, plus the existing per-transfer wait cost.
		const int cycles = int(m_cyc_instruction[0x51cc])
			+ int(m_cyc_dbcc_f_noexp) + 3 * m_ram_wait_cycles;
		if (cycles <= 0) return;
		const unsigned iterations = std::min(counter, unsigned((m_icount - 1) / cycles));
		// Leave a positive budget for the ordinary core to execute at least
		// one instruction, handling terminal DBRA/prefetch and slice overrun.
		// No scheduler deadline is crossed by the batched iterations.
		m_dar[4] = (m_dar[4] & 0xffff0000) | (counter - iterations);
		adjust_icount(-int(iterations * cycles));
	}
	void ram_wait(offs_t address, unsigned transfers)
	{
		const u32 physical = address & 0xffffff;
		if (physical >= 0x800000 && physical <= 0xbfffff)
			adjust_icount(-int(m_ram_wait_cycles * transfers));
	}
	bool alignment(offs_t address, const char *operation)
	{
		if (!(address & 1)) return false;
		if (!m_alignment_assist)
			fatalerror("DS90 unresolved CPU32 address error: %s pc=%08x address=%08x\n", operation, u32(pc()), u32(address));
		if (m_alignment_events++ < 16)
			DS90_TRACE("DS90 ROM-ALIGNMENT-ASSIST %s pc=%08x address=%08x\n", operation, u32(pc()), u32(address));
		return true;
	}
	bool m_alignment_assist = false;
	bool m_delay_acceleration = true;
	u32 m_alignment_events = 0;
	u64 m_idle_first_cycle = 0;
	unsigned m_ram_wait_cycles = 0;
};
DECLARE_DEVICE_TYPE(DS90_CPU, ds90_cpu_device)
DEFINE_DEVICE_TYPE(DS90_CPU, ds90_cpu_device, "ds90cpu", "DECserver CPU32 bring-up")
ds90_cpu_device::ds90_cpu_device(const machine_config &config, const char *tag, device_t *owner, u32 clock)
	: fscpu32_device(config, tag, owner, clock, DS90_CPU, address_map_constructor())
{ }

namespace {

volatile std::sig_atomic_t serial_stop_requested = 0;
void serial_stop(int) { serial_stop_requested = 1; }

class ds90tl_state : public driver_device
{
public:
	ds90tl_state(const machine_config &config, device_type type, const char *tag)
		: driver_device(config, type, tag), m_cpu(*this, "maincpu"),
		  m_lance(*this, "lance"), m_nvram(*this, "configram"), m_uart(*this, "uart%u", 0U), m_ram(*this, "ram")
	{ }
	~ds90tl_state() override;
	void ds90tl(machine_config &config);

protected:
	void machine_start() override;
	void machine_reset() override;

private:
	void memory_map(address_map &map);
	void load_mac();
	u16 boot_r(offs_t offset) { return m_boot[offset]; }
	u16 identity_r(offs_t offset)
	{
		// Provisional board-clock acknowledge, inferred from the ISR's TST.B.
		if (offset == 0 && !machine().side_effects_disabled())
			m_cpu->set_input_line(6, CLEAR_LINE);
		return (u16(m_mac[offset * 2]) << 8) | m_mac[offset * 2 + 1];
	}
	u16 unexpected_r(offs_t offset, u16 mask = ~0);
	void unexpected_w(offs_t offset, u16 data, u16 mask = ~0);
	u16 peripheral_r(offs_t offset, u16 mask = ~0);
	void peripheral_w(offs_t offset, u16 data, u16 mask = ~0);
	template<unsigned Block> u16 uart_r(offs_t offset, u16 mask = ~0);
	template<unsigned Block> void uart_w(offs_t offset, u16 data, u16 mask = ~0);
	u16 dma_r(offs_t offset);
	void dma_w(offs_t offset, u16 data, u16 mask = ~0);
	void lance_irq(int state);
	int nvram_ready()
	{
		auto &space = m_cpu->space(AS_PROGRAM);
		// MNENG3 queue head and pending-work flag, not command handlers.
		return !space.read_dword(0x0798fb20) && !(space.read_byte(0x0798fa86) & 1);
	}
	void record(const char *kind, u32 address, u16 data, u16 mask);
	void dump_state();
	TIMER_CALLBACK_MEMBER(observe);
	TIMER_CALLBACK_MEMBER(tpu_complete);
	TIMER_CALLBACK_MEMBER(clock_tick);
	TIMER_CALLBACK_MEMBER(uart_probe);
	TIMER_CALLBACK_MEMBER(serial_poll);
	void serial_transmit(unsigned port, u8 data);
	void modem_inputs(unsigned block);
	void modem_poll();
	bool modem_dtr(unsigned port);
	std::string modem_status(unsigned port);
	int m_modem_socket = -1;
	std::string m_modem_path;
	bool m_dsr[8] = {true,true,true,true,true,true,true,true};
	u8 m_output_pins[4] = {0xff,0xff,0xff,0xff};
	int m_pty[8] = {-1,-1,-1,-1,-1,-1,-1,-1};
	int m_pty_slave[8] = {-1,-1,-1,-1,-1,-1,-1,-1};
	bool m_serialsim[8] = {};
	int m_host_dtr[8] = {-1,-1,-1,-1,-1,-1,-1,-1};
	std::deque<u8> m_serial_output[8];
	emu_timer *m_serial_timer = nullptr;
	required_device<ds90_cpu_device> m_cpu;
	required_device<am7990_device> m_lance;
	required_device<ds90_nvram_device> m_nvram;
	required_device_array<mc68681_device, 4> m_uart;
	required_shared_ptr<u16> m_ram;
	std::array<u8, 6> m_mac{0x02, 0x90, 0x00, 0x00, 0x00, 0x01};
	u16 m_boot[0x1000]{};
	u16 m_peripheral[0x300]{}; // FFFA00..FFFFFF, includes TPU parameter RAM
	u32 m_events = 0;
	u32 m_ticks = 0;
	u32 m_clock_ticks = 0;
	unsigned m_probe_port = 0;
	unsigned m_probe_count = 0;
	std::vector<u8> m_probe_data;
	unsigned m_serial_events = 0;
	unsigned m_uart_commands[8]{};
	emu_timer *m_observer = nullptr;
	emu_timer *m_tpu_timer = nullptr;
	emu_timer *m_clock_timer = nullptr;
	emu_timer *m_probe_timer = nullptr;
};

void ds90tl_state::dump_state()
{
	DS90_TRACE("DS90 STATE pc=%08x sp=%08x vbr=%08x sr=%04x\n",
		u32(m_cpu->pc()), u32(m_cpu->state_int(M68K_SP)),
		u32(m_cpu->state_int(M68K_VBR)), u16(m_cpu->state_int(M68K_SR)));
	for (unsigned i = 0; i < 8; ++i)
		DS90_TRACE("DS90 STATE d%u=%08x a%u=%08x\n", i,
			u32(m_cpu->state_int(M68K_D0 + i)), i, u32(m_cpu->state_int(M68K_A0 + i)));
}

void ds90tl_state::record(const char *kind, u32 address, u16 data, u16 mask)
{
	if (machine().side_effects_disabled()) return;
	if (m_events++ < 300)
		DS90_TRACE("DS90 %s pc=%08x address=%06x data=%04x mask=%04x\n",
			kind, u32(m_cpu->pc()), address, data, mask);
}

u16 ds90tl_state::unexpected_r(offs_t offset, u16 mask)
{
	if (!machine().side_effects_disabled())
	{
		dump_state();
		fatalerror("DS90 unsupported read pc=%08x address=%06x mask=%04x\n",
			u32(m_cpu->pc()), u32(offset * 2), mask);
	}
	return 0xffff;
}

void ds90tl_state::unexpected_w(offs_t offset, u16 data, u16 mask)
{
	dump_state();
	fatalerror("DS90 unsupported write pc=%08x address=%06x data=%04x mask=%04x\n",
		u32(m_cpu->pc()), u32(offset * 2), data, mask);
}

u16 ds90tl_state::peripheral_r(offs_t offset, u16 mask)
{
	const u32 address = 0xfffa00 + offset * 2;
	u16 value = m_peripheral[offset];
	// Reset-status register: a synthetic cold power-on, not captured ROM state.
	if (address == 0xfffa06) value = 0x0080;
	if (address == 0xfffe20)
	{
		// Functional substitution for the recovered TPU receive/DUART
		// status paths. Physical signal routing and edge latches are unknown.
		for (unsigned block = 0; block < 4; ++block)
		{
			if (m_uart[block]->m_chanA->read_chan_reg(1) & 1) value |= 1U << (block * 2);
			if (m_uart[block]->m_chanB->read_chan_reg(1) & 1) value |= 1U << (block * 2 + 1);
			if (m_uart[block]->irq_pending()) value |= 1U << (8 + block);
		}
		if (value && m_serial_events++ < 32)
			DS90_TRACE("DS90 SERIAL-STATUS pc=%08x cisr=%04x\n", u32(m_cpu->pc()), value);
	}
	record("READ-INTERNAL", address, value, mask);
	return value;
}

void ds90tl_state::peripheral_w(offs_t offset, u16 data, u16 mask)
{
	const u32 address = 0xfffa00 + offset * 2;
	record("WRITE-INTERNAL", address, data, mask);
	if (address == 0xfffe20)
		m_peripheral[offset] &= data | ~mask; // CISR bits clear when zero is written
	else
		m_peripheral[offset] = (m_peripheral[offset] & ~mask) | (data & mask);
	if (address == 0xfffe18 || address == 0xfffe1a)
		m_tpu_timer->adjust(attotime::from_usec(2));
	if (address == 0xfffe1c)
	{
		// Channel 14 priority gates the recovered board-clock path. The
		// firmware ISR divides the incoming pulses by approximately 16 before
		// adding 1953 + fractional microseconds (512 guest ticks/second).
		// The 8192 Hz pulse rate is inferred, not measured from hardware.
		// This substitutes the observable clock, not TPU microcode execution.
		if (m_peripheral[offset] & 0x3000)
			m_clock_timer->adjust(attotime::from_hz(8192), 0, attotime::from_hz(8192));
		else
		{
			m_clock_timer->adjust(attotime::never);
			m_cpu->set_input_line(6, CLEAR_LINE);
		}
	}
}

TIMER_CALLBACK_MEMBER(ds90tl_state::clock_tick)
{
	if (++m_clock_ticks <= 3)
		DS90_TRACE("DS90 CLOCK tick=%u pc=%08x sr=%04x vector=%08x\n", m_clock_ticks,
			u32(m_cpu->pc()), u16(m_cpu->state_int(M68K_SR)),
			m_cpu->space(AS_PROGRAM).read_dword(m_cpu->state_int(M68K_VBR) + 0x78));
	m_cpu->set_input_line(6, ASSERT_LINE);
}

// Host byte transport: PTYs plus sideband, or serialsim TTY modem ioctls.
ds90tl_state::~ds90tl_state()
{
	if (m_modem_socket >= 0)
	{
		::close(m_modem_socket);
		::unlink(m_modem_path.c_str());
	}
	for (unsigned port = 0; port < 8; ++port)
	{
		if (m_serialsim[port] && m_pty[port] >= 0)
		{
			int bit = TIOCM_DTR;
			::ioctl(m_pty[port], TIOCMBIC, &bit);
		}
		if (m_pty[port] >= 0) ::close(m_pty[port]);
		if (m_pty_slave[port] >= 0) ::close(m_pty_slave[port]);
		m_pty[port] = m_pty_slave[port] = -1;
	}
}

void ds90tl_state::serial_transmit(unsigned port, u8 data)
{
	// Called when the DUART actually moves THR to the shift register, after
	// CTS/DSR gating. A CPU THR write alone is not transmitted output.
	DS90_TRACE("DS90 UART-TX port=%u byte=%02x char=%c\n",
		port + 1, data, data >= 32 && data < 127 ? data : '.');
	if (m_pty[port] < 0) return;
	if (m_serial_output[port].size() >= 65536)
		fatalerror("Serial output queue full on port %u; attach a terminal\n", port + 1);
	m_serial_output[port].push_back(data);
}

void ds90tl_state::modem_inputs(unsigned block)
{
	// Firmware masks at 079423c4/c8 select IP0 for A and IP2 for B.
	// Mirror B onto the native CTS input as a functional board substitution;
	// the physical fan-out/routing has not been traced on the real PCB.
	m_uart[block]->ip0_w(!m_dsr[block * 2]);
	m_uart[block]->ip1_w(!m_dsr[block * 2 + 1]);
	m_uart[block]->ip2_w(!m_dsr[block * 2 + 1]);
	m_uart[block]->m_chanA->tx_cts_w(m_dsr[block * 2]);
	m_uart[block]->m_chanB->tx_cts_w(m_dsr[block * 2 + 1]);
}

bool ds90tl_state::modem_dtr(unsigned port)
{
	duart_channel &channel = port & 1 ? *m_uart[port / 2]->m_chanB : *m_uart[port / 2]->m_chanA;
	// The DUART calls this output RTS; the 90TL connector exposes it as DTR.
	return !BIT(m_output_pins[port / 2], port & 1)
		&& !((channel.read_MR1() & 0x80) && channel.rx_fifo_full());
}

std::string ds90tl_state::modem_status(unsigned port)
{
	duart_channel &channel = port & 1 ? *m_uart[port / 2]->m_chanB : *m_uart[port / 2]->m_chanA;
	char status[512];
	std::snprintf(status, sizeof(status),
		"{\"port\":%u,\"dsr\":%u,\"dtr\":%u,\"dsr_flow\":%u,\"rx_dtr_flow\":%u,\"mr1\":%u,\"mr2\":%u,\"sr\":%u,\"input_pins\":%u,\"rx_enabled\":%u,\"tx_enabled\":%u,\"tx_queued\":%zu}\n",
		port + 1, unsigned(m_dsr[port]), unsigned(modem_dtr(port)),
		unsigned(bool(channel.read_MR2() & 0x10)), unsigned(bool(channel.read_MR1() & 0x80)),
		unsigned(channel.read_MR1()), unsigned(channel.read_MR2()), unsigned(channel.read_chan_reg(1)),
		unsigned(m_uart[port / 2]->read(13)), unsigned(channel.receiver_enabled()),
		unsigned(channel.transmitter_enabled()), m_serial_output[port].size());
	return status;
}

void ds90tl_state::modem_poll()
{
	// Bounded work per tick, so a busy control client cannot starve the CPU.
	for (unsigned count = 0; m_modem_socket >= 0 && count < 16; ++count)
	{
		char request[256];
		sockaddr_un peer{};
		socklen_t peer_size = sizeof(peer);
		const ssize_t length = ::recvfrom(m_modem_socket, request, sizeof(request), 0,
			reinterpret_cast<sockaddr *>(&peer), &peer_size);
		if (length < 0) break;
		std::istringstream input(std::string(request, length));
		std::string command, signal, trailing;
		unsigned port = 0;
		int value = -1;
		input >> command >> port;
		std::string reply = "{\"error\":\"Use GET port or SET port DSR 0|1; ports 1..8; only DTR/DSR exist\"}\n";
		if (input && port >= 1 && port <= 8)
		{
			bool valid = false;
			if (command == "GET") valid = !(input >> trailing);
			else if (command == "SET")
			{
				if ((input >> signal >> value) && signal == "DSR" && (value == 0 || value == 1) && !(input >> trailing))
				{
					if (m_serialsim[port - 1])
					{
						reply = "{\"error\":\"DSR is owned by the serialsim device\"}\n";
						::sendto(m_modem_socket, reply.data(), reply.size(), MSG_NOSIGNAL,
							reinterpret_cast<sockaddr *>(&peer), peer_size);
						continue;
					}
					m_dsr[port - 1] = value != 0;
					modem_inputs((port - 1) / 2);
					DS90_TRACE("DS90 MODEM port=%u DSR=%d\n", port, value);
					valid = true;
				}
			}
			if (valid) reply = modem_status(port - 1);
		}
		::sendto(m_modem_socket, reply.data(), reply.size(), MSG_NOSIGNAL,
			reinterpret_cast<sockaddr *>(&peer), peer_size);
	}
}

TIMER_CALLBACK_MEMBER(ds90tl_state::serial_poll)
{
	if (serial_stop_requested) { machine().schedule_exit(); return; }
	modem_poll();
	for (unsigned port = 0; port < 8; ++port)
	{
		if (m_pty[port] < 0) continue;
		if (m_serialsim[port])
		{
			const int dtr = modem_dtr(port);
			int bit = TIOCM_DTR, status = 0;
			if (dtr != m_host_dtr[port])
			{
				if (::ioctl(m_pty[port], dtr ? TIOCMBIS : TIOCMBIC, &bit))
					fatalerror("Cannot publish serialsim DTR on port %u: %s\n", port + 1, std::strerror(errno));
				m_host_dtr[port] = dtr;
			}
			if (::ioctl(m_pty[port], TIOCMGET, &status))
				fatalerror("Cannot read serialsim DSR on port %u: %s\n", port + 1, std::strerror(errno));
			const bool dsr = (status & TIOCM_DSR) != 0;
			if (dsr != m_dsr[port]) { m_dsr[port] = dsr; modem_inputs(port / 2); }
		}
		auto &pending = m_serial_output[port];
		while (!pending.empty())
		{
			const u8 byte = pending.front();
			if (::write(m_pty[port], &byte, 1) != 1) break;
			DS90_TRACE("DS90 PTY-TX port=%u byte=%02x\n", port + 1, byte);
			pending.pop_front();
		}
		duart_channel &channel = port & 1 ? *m_uart[port / 2]->m_chanB : *m_uart[port / 2]->m_chanA;
		// A disabled DUART receiver discards arriving characters.  Drain the
		// host TTY even when disabled so old input cannot reappear on enable.
		if (!channel.receiver_enabled() || !channel.rx_fifo_full())
		{
			u8 byte;
			if (::read(m_pty[port], &byte, 1) == 1)
			{
				if (channel.receiver_enabled())
					channel.rx_fifo_push(byte, 0);
				DS90_TRACE("DS90 PTY-RX port=%u byte=%02x\n", port + 1, byte);
			}
		}
	}
}

TIMER_CALLBACK_MEMBER(ds90tl_state::uart_probe)
{
	if (!m_probe_port || m_probe_count >= m_probe_data.size()) return;
	const unsigned port = m_probe_port - 1;
	duart_channel &channel = port & 1 ? *m_uart[port / 2]->m_chanB : *m_uart[port / 2]->m_chanA;
	if (channel.read_chan_reg(1) & 1)
	{
		m_probe_timer->adjust(attotime::from_seconds(1)); // diagnostic backpressure
		return;
	}
	const u8 data = m_probe_data[m_probe_count];
	DS90_TRACE("DS90 FIFO-INJECT port=%u byte=%02x csr=%02x mr1=%02x mr2=%02x sr=%02x tx_rate=%d\n",
		m_probe_port, data, channel.get_chan_CSR(), channel.read_MR1(), channel.read_MR2(),
		channel.read_chan_reg(1), channel.get_tx_rate());
	// Diagnostic FIFO injection only: bypasses receiver enable, framing,
	// baud clocks and modem pins. Wait for an empty FIFO before the next byte.
	channel.rx_fifo_push(data, 0);
	if (++m_probe_count < m_probe_data.size()) m_probe_timer->adjust(attotime::from_seconds(1));
}

TIMER_CALLBACK_MEMBER(ds90tl_state::tpu_complete)
{
	// Explicit provisional bootstrap substitution: complete requests only.
	// No claim that TPU function/parameter side effects are implemented yet.
	m_peripheral[(0xfffe18 - 0xfffa00) / 2] = 0;
	m_peripheral[(0xfffe1a - 0xfffa00) / 2] = 0;
}

template<unsigned Block> u16 ds90tl_state::uart_r(offs_t offset, u16 mask)
{
	const u8 value = m_uart[Block]->read(offset);
	if ((offset == 3 || offset == 11) && !machine().side_effects_disabled())
		DS90_TRACE("DS90 UART-RX port=%u byte=%02x pc=%08x\n",
			Block * 2 + (offset == 11) + 1, value, u32(m_cpu->pc()));
	record("READ-UART", 0x400000 + Block * 0x20 + offset * 2, value, mask);
	return u16(value) << 8; // guest uses byte registers at even addresses
}

template<unsigned Block> void ds90tl_state::uart_w(offs_t offset, u16 data, u16 mask)
{
	record("WRITE-UART", 0x400000 + Block * 0x20 + offset * 2, data, mask);
	if (mask & 0xff00)
	{
		const u8 value = data >> 8;
		const unsigned port = Block * 2 + (offset >= 8);
		duart_channel &channel = offset >= 8 ? *m_uart[Block]->m_chanB : *m_uart[Block]->m_chanA;
		const u8 before = channel.read_chan_reg(1);
		if (offset == 3 || offset == 11)
			DS90_TRACE("DS90 UART-THR port=%u byte=%02x char=%c sr_before=%02x\n",
				Block * 2 + (offset == 11) + 1, value, value >= 32 && value < 127 ? value : '.', before);
		// 2692-family extended commands assert/negate OP0/OP1. The
		// generic 68681 masks command bit 7 and would misdecode 0x90.
		if ((offset == 2 || offset == 10) && ((value & 0xf0) == 0x80 || (value & 0xf0) == 0x90))
		{
			m_uart[Block]->write((value & 0xf0) == 0x80 ? 14 : 15, 1U << (port & 1));
			m_uart[Block]->write(offset, value & 0x0f);
		}
		else
			m_uart[Block]->write(offset, value);
		if ((offset == 2 || offset == 10) && m_uart_commands[port]++ < 32)
			DS90_TRACE("DS90 UART-CMD port=%u byte=%02x sr_before=%02x sr_after=%02x pc=%08x\n",
				port + 1, value, before, channel.read_chan_reg(1), u32(m_cpu->pc()));
	}
}

u16 ds90tl_state::dma_r(offs_t offset)
{
	// MAME LANCE supplies a byte address and expects a numeric 16-bit word.
	return m_cpu->space(AS_PROGRAM).read_word(offset & 0xffffff);
}

void ds90tl_state::dma_w(offs_t offset, u16 data, u16 mask)
{
	m_cpu->space(AS_PROGRAM).write_word(offset & 0xffffff, data, mask);
}

void ds90tl_state::lance_irq(int state)
{
	// MAME LANCE's callback is active-low.
	DS90_TRACE("DS90 LANCE-IRQ asserted=%u pc=%08x\n", unsigned(!state), u32(m_cpu->pc()));
	m_cpu->set_input_line(3, state ? CLEAR_LINE : ASSERT_LINE);
}

void ds90tl_state::memory_map(address_map &map)
{
	map.global_mask(0x00ffffff); // provisional 24-bit external decode
	map(0x000000, 0xffffff).rw(FUNC(ds90tl_state::unexpected_r), FUNC(ds90tl_state::unexpected_w));
	map(0x000000, 0x001fff).r(FUNC(ds90tl_state::boot_r));
	// Provisional erased configuration-store window. Firmware checksum and
	// readback routines address bytes relative to 0x100c00; size unconfirmed.
	map(0x100000, 0x10ffff).ram().w(m_nvram, FUNC(ds90_nvram_device::write)).share("configram");
	map(0x200000, 0x200005).r(FUNC(ds90tl_state::identity_r));
	map(0x300000, 0x300003).rw(m_lance, FUNC(am7990_device::regs_r), FUNC(am7990_device::regs_w));
	map(0x400000, 0x40001f).rw(FUNC(ds90tl_state::uart_r<0>), FUNC(ds90tl_state::uart_w<0>));
	map(0x400020, 0x40003f).rw(FUNC(ds90tl_state::uart_r<1>), FUNC(ds90tl_state::uart_w<1>));
	map(0x400040, 0x40005f).rw(FUNC(ds90tl_state::uart_r<2>), FUNC(ds90tl_state::uart_w<2>));
	map(0x400060, 0x40007f).rw(FUNC(ds90tl_state::uart_r<3>), FUNC(ds90tl_state::uart_w<3>));
	map(0x800000, 0xbfffff).ram().share("ram");
	map(0xfff000, 0xfff7ff).ram();
	map(0xfffa00, 0xffffff).rw(FUNC(ds90tl_state::peripheral_r), FUNC(ds90tl_state::peripheral_w));
}

void ds90tl_state::load_mac()
{
	const auto path = std::filesystem::path(machine().options().nvram_directory()) / machine().basename() / "mac.bin";
	const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
	{
		if (errno == ENOENT) return;
		fatalerror("Cannot read MAC file %s: %s\n", path.c_str(), std::strerror(errno));
	}

	struct stat status{};
	const bool regular = !::fstat(fd, &status) && S_ISREG(status.st_mode);
	// Read one extra byte to reject trailing data, including a newline.
	std::array<u8, 7> bytes;
	size_t done = 0;
	ssize_t count = 0;
	while (regular && done < bytes.size())
	{
		count = ::read(fd, bytes.data() + done, bytes.size() - done);
		if (count < 0 && errno == EINTR) continue;
		if (count <= 0) break;
		done += count;
	}
	::close(fd);
	if (!regular || count < 0 || done != m_mac.size())
		fatalerror("MAC file %s must be a readable regular file with exactly six raw bytes\n", path.c_str());
	const auto end = bytes.begin() + m_mac.size();
	if ((bytes[0] & 1) || std::all_of(bytes.begin(), end, [](u8 byte) { return byte == 0; }))
		fatalerror("MAC file %s must contain a nonzero unicast Ethernet address\n", path.c_str());
	std::copy(bytes.begin(), end, m_mac.begin());
}

void ds90tl_state::machine_start()
{
	load_mac();
	m_serial_timer = timer_alloc(FUNC(ds90tl_state::serial_poll), this);
	const char *serial = std::getenv("DS90_SERIAL_PTY");
	const bool use_pty = serial && std::string_view(serial) == "1";
	bool use_serialsim = false;
	for (unsigned port = 1; port <= 8; ++port)
	{
		const char *path = std::getenv(("DS90_SERIALSIM_" + std::to_string(port)).c_str());
		use_serialsim |= path && *path;
	}
	if (use_pty || use_serialsim)
	{
		serial_stop_requested = 0;
		std::signal(SIGINT, serial_stop);
		std::signal(SIGTERM, serial_stop);
		if (use_pty)
		{
			const char *control = std::getenv("DS90_SERIAL_CONTROL");
			if (!control || !*control) fatalerror("Missing serial control socket path\n");
			m_modem_path = control;
			sockaddr_un address{};
			address.sun_family = AF_UNIX;
			if (m_modem_path.size() >= sizeof(address.sun_path)) fatalerror("Serial control socket path too long\n");
			std::strcpy(address.sun_path, m_modem_path.c_str());
			m_modem_socket = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
			if (m_modem_socket < 0) fatalerror("Cannot create serial control socket\n");
			if (::bind(m_modem_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)))
			{
				::close(m_modem_socket); m_modem_socket = -1;
				fatalerror("Cannot bind serial control socket %s: %s\n", control, std::strerror(errno));
			}
			if (::chmod(control, 0600)) fatalerror("Cannot restrict serial control socket permissions\n");
			std::fprintf(stderr, "DS90 SERIAL control=%s (DTR/DSR; terminal defaults DSR=1)\n", control);
		}
		for (unsigned port = 0; port < 8; ++port)
		{
			const std::string key = "DS90_SERIALSIM_" + std::to_string(port + 1);
			const char *external = std::getenv(key.c_str());
			if (external && *external)
			{
				m_pty[port] = ::open(external, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
				if (m_pty[port] < 0 || ::flock(m_pty[port], LOCK_EX | LOCK_NB))
					fatalerror("Cannot open/lock serialsim port %u at %s: %s\n", port + 1, external, std::strerror(errno));
				unsigned remote = 0;
				if (::ioctl(m_pty[port], _IOR('T', 0xe9, unsigned int), &remote))
					fatalerror("Not a serialsim pipe: %s\n", external);
				termios settings{};
				if (::tcgetattr(m_pty[port], &settings)) fatalerror("Cannot read serialsim termios\n");
				::cfmakeraw(&settings);
				settings.c_cflag |= CLOCAL | CREAD | HUPCL;
				::cfsetispeed(&settings, B115200); ::cfsetospeed(&settings, B115200);
				if (::tcsetattr(m_pty[port], TCSANOW, &settings)) fatalerror("Cannot set serialsim raw mode\n");
				m_serialsim[port] = true;
				std::fprintf(stderr, "DS90 SERIAL port=%u path=%s backend=serialsim\n", port + 1, external);
				continue;
			}
			if (!use_pty) continue;
			m_pty[port] = ::posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
			if (m_pty[port] < 0 || ::grantpt(m_pty[port]) || ::unlockpt(m_pty[port]))
				fatalerror("Cannot allocate serial PTY: %s\n", std::strerror(errno));
			const char *path = ::ptsname(m_pty[port]);
			if (!path) fatalerror("Cannot resolve serial PTY\n");
			// Keep the slave open across terminal disconnects and disable echo.
			m_pty_slave[port] = ::open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
			termios settings{};
			if (m_pty_slave[port] < 0 || ::tcgetattr(m_pty_slave[port], &settings))
				fatalerror("Cannot configure serial PTY\n");
			::cfmakeraw(&settings);
			if (::tcsetattr(m_pty_slave[port], TCSANOW, &settings)) fatalerror("Cannot set raw serial PTY\n");
			std::fprintf(stderr, "DS90 SERIAL port=%u path=%s\n", port + 1, path);
		}
		m_serial_timer->adjust(attotime::from_msec(1), 0, attotime::from_msec(1));
	}
	m_observer = timer_alloc(FUNC(ds90tl_state::observe), this);
	m_tpu_timer = timer_alloc(FUNC(ds90tl_state::tpu_complete), this);
	m_clock_timer = timer_alloc(FUNC(ds90tl_state::clock_tick), this);
	m_probe_timer = timer_alloc(FUNC(ds90tl_state::uart_probe), this);
}

void ds90tl_state::machine_reset()
{
	auto &space = m_cpu->space(AS_PROGRAM);
	m_clock_timer->adjust(attotime::never);
	m_cpu->set_input_line(6, CLEAR_LINE);
	m_probe_timer->adjust(attotime::never);
	const char *probe = std::getenv("DS90_UART_PROBE_PORT");
	m_probe_port = probe ? std::clamp(std::atoi(probe), 0, 8) : 0;
	m_probe_count = m_serial_events = 0;
	m_probe_data.clear();
	const char *probe_hex = std::getenv("DS90_UART_PROBE_HEX");
	const std::string hex = probe_hex ? probe_hex : "0d0d0d";
	if (hex.size() > 256 || (hex.size() & 1)) fatalerror("Invalid diagnostic UART input length\n");
	for (unsigned i = 0; i < hex.size(); i += 2)
	{
		const std::string byte = hex.substr(i, 2);
		char *end = nullptr;
		const unsigned long value = std::strtoul(byte.c_str(), &end, 16);
		if (end != byte.c_str() + 2) fatalerror("Invalid diagnostic UART hex input\n");
		m_probe_data.push_back(u8(value));
	}
	for (unsigned block = 0; block < 4; ++block)
	{
		m_uart[block]->ip3_w(1); m_uart[block]->ip4_w(1);
		m_uart[block]->ip5_w(1); m_uart[block]->ip6_w(1);
		modem_inputs(block);
	}
	std::fill(std::begin(m_uart_commands), std::end(m_uart_commands), 0);
	if (m_probe_port)
	{
		const char *when = std::getenv("DS90_UART_PROBE_AT");
		m_probe_timer->adjust(attotime::from_seconds(when ? std::clamp(std::atoi(when), 1, 55) : 20));
	}
	std::fill_n(&m_ram[0], 0x400000 / 2, 0);
	std::fill(std::begin(m_peripheral), std::end(m_peripheral), 0);
	std::fill(std::begin(m_boot), std::end(m_boot), 0);
	// All inherited exception vectors stop at a distinct synthetic sentinel.
	for (unsigned vector = 2; vector < 256; ++vector)
	{
		const u32 destination = 0x1000 + vector * 4;
		m_boot[vector * 2] = destination >> 16;
		m_boot[vector * 2 + 1] = destination;
		m_boot[destination / 2] = 0x60fe; // BRA to self, reported by observer
	}
	m_boot[0] = 0x07bf; m_boot[1] = 0xf000; // inherited SP
	m_boot[2] = 0x0787; m_boot[3] = 0x13f8; // MNENG3 startup, bypass debugger
	const auto *image = memregion("firmware")->base();
	for (unsigned i = 0; i < memregion("firmware")->bytes(); ++i)
		space.write_byte(0x805000 + i, image[i]);
	// Start with a clear ROM status byte. The image leaves it at 0xff,
	// which sets INITIALIZE DISABLE and reports ROM state we do not supply.
	space.write_byte(0x80500d, 0x00);
	// Handoff memory-size field consumed by 0x07940578.
	space.write_dword(0x8051b6, 0x400000);
	// ROM port-diagnostic state, not a presence mask: startup ORs the
	// transient word into both halves of the persistent status longword.
	// Report healthy ports. 0x00ff incorrectly marks every port unavailable.
	space.write_dword(0x80500e, 0);
	space.write_word(0x80501e, 0);
	// The downloaded image contains stale per-port checksum failures (0x4040).
	// 07940502 starts with these flags and only sets further failing bits;
	// 0787a506 then forces defaults for a flagged port even if its record is
	// valid. Clear the inherited low-16 record-6 flags before validation, not
	// the computed results. Preserve unrelated server/factory metadata flags.
	space.write_dword(0x805016, space.read_dword(0x805016) & 0xffff0000);
	// Supply erased factory fields from this image's own fallback constants.
	// Forcing header bits 19..21 instead calls 079406de, which ALSO marks
	// server parameters invalid (bit 18), bypassing a valid saved record.
	// These are provisional factory values, not user settings or a checksum
	// bypass. Preserve populated fields and let firmware validate record 5.
	struct factory_field { u32 offset, source, length; };
	static constexpr factory_field fields[] = {
		{ 0x08, 0x0786c264, 14 },
		{ 0x1e, 0x0786c272, 20 },
		{ 0x32, 0x0786c286, 8 }
	};
	unsigned provisioned = 0;
	for (const auto &field : fields)
	{
		bool erased = true;
		for (unsigned i = 0; i < field.length; ++i)
			erased &= space.read_byte(0x100c00 + field.offset + i) == 0xff;
		if (!erased) continue;
		for (unsigned i = 0; i < field.length; ++i)
			space.write_byte(0x100c00 + field.offset + i, image[field.source - 0x07805000 + i]);
		++provisioned;
	}
	DS90_TRACE("DS90 NVRAM provisioned_erased_factory_fields=%u\n", provisioned);
	// Firmware fatal-report callback normally belongs to the inherited ROM.
	// Preserve its report fields and stop, rather than jumping through zero.
	m_boot[0x1400 / 2] = 0x60fe;
	space.write_dword(0x8051a2, 0x1400);
	const char *tap = std::getenv("DS90_TAP_NAME");
	if (tap && *tap)
	{
		m_lance->set_interface(0); // the explicitly selected taptun provider
		if (m_lance->get_interface() != 0)
			fatalerror("Cannot attach LANCE to TAP %s; check TAP ownership and permissions\n", tap);
		DS90_TRACE("DS90 NETWORK attached tap=%s mac=%02x:%02x:%02x:%02x:%02x:%02x\n", tap,
			unsigned(m_mac[0]), unsigned(m_mac[1]), unsigned(m_mac[2]),
			unsigned(m_mac[3]), unsigned(m_mac[4]), unsigned(m_mac[5]));
	}
	else if (m_lance->get_interface() >= 0)
		m_lance->set_interface(-1);
	m_events = m_ticks = m_clock_ticks = 0;
	DS90_TRACE("DS90 BOOT image=MNENG3 ram=4194304 entry=078713f8 sp=07bff000 vbr=0\n"
		"DS90 EXPERIMENTAL handoff: synthetic vectors/RAM-size; TPU completion substitution; host network opt-in via TAP\n");
	m_observer->adjust(attotime::from_msec(1), 0, attotime::from_msec(1));
}

TIMER_CALLBACK_MEMBER(ds90tl_state::observe)
{
	const u32 pc = m_cpu->pc();
	const u32 sp = m_cpu->state_int(M68K_SP);
	if (pc == 0x1400)
	{
		auto &space = m_cpu->space(AS_PROGRAM);
		dump_state();
		for (unsigned i = 0; i < 64; ++i)
			DS90_TRACE("DS90 REPORT-STACK address=%08x data=%08x\n", sp + i * 4,
				space.read_dword(sp + i * 4));
		for (unsigned reg : { M68K_A4, M68K_A5 })
		{
			const u32 base = m_cpu->state_int(reg);
			if ((base & 0xffffff) < 0x800000 || (base & 0xffffff) > 0xbfffc0) continue;
			for (unsigned i = 0; i < 16; ++i)
				DS90_TRACE("DS90 OBJECT address=%08x data=%08x\n", base + i * 4,
					space.read_dword(base + i * 4));
		}
		fatalerror("DS90 firmware fatal code=%04x caller=%08x parameter=%08x report_sp=%08x\n",
			space.read_word(0x805036), space.read_dword(0x805028),
			space.read_dword(0x805032), space.read_dword(0x80502c));
	}
	if (pc >= 0x1000 && pc < 0x1400)
	{
		dump_state();
		for (unsigned i = 0; i < 32; ++i)
			DS90_TRACE("DS90 STACK address=%08x data=%08x\n", sp + i * 4,
				m_cpu->space(AS_PROGRAM).read_dword(sp + i * 4));
		fatalerror("DS90 inherited exception vector=%u pc=%08x sp=%08x saved_pc=%08x\n",
			(pc - 0x1000) / 4, pc, sp, m_cpu->space(AS_PROGRAM).read_dword(sp + 2));
	}
	if (++m_ticks <= 10 || m_ticks % 100 == 0)
		DS90_TRACE("DS90 PROGRESS ms=%u pc=%08x sp=%08x sr=%04x clock_ticks=%u guest_us=%08x\n",
			m_ticks, pc, sp, u16(m_cpu->state_int(M68K_SR)), m_clock_ticks,
			m_cpu->space(AS_PROGRAM).read_dword(0xfff024));
}

void ds90tl_state::ds90tl(machine_config &config)
{
	// SYNCR=0x9b00 selects W=1, X=0, Y=27. With a provisional
	// 32768 Hz reference: 32768 * 4 * (27+1) * 2^(2*1+0).
	DS90_CPU(config, m_cpu, 14'680'064); // reference crystal not measured
	m_cpu->set_addrmap(AS_PROGRAM, &ds90tl_state::memory_map);
	AM7990(config, m_lance, 20'000'000);
	// File-backed approximation only; physical storage and write protocol
	// are not yet identified. Preserve bytes across resets and invocations.
	DS90_NVRAM(config, m_nvram, 0);
	m_nvram->ready_cb().set(FUNC(ds90tl_state::nvram_ready));
	m_lance->dma_in().set(FUNC(ds90tl_state::dma_r));
	m_lance->dma_out().set(FUNC(ds90tl_state::dma_w));
	m_lance->intr_out().set(FUNC(ds90tl_state::lance_irq));
	for (unsigned i = 0; i < 4; ++i)
		{
		MC68681(config, m_uart[i], 3'686'400); // exact variant still provisional
		const char *lazy = std::getenv("DS90_DUART_LAZY");
		m_uart[i]->set_lazy_timer(!lazy || std::string_view(lazy) != "0");
		m_uart[i]->outport_cb().set([this, i](u8 pins) { m_output_pins[i] = pins; });
		m_uart[i]->subdevice<duart_channel>("cha")->byte_tx_cb().set([this, i](u8 data) { serial_transmit(i * 2, data); });
		m_uart[i]->subdevice<duart_channel>("chb")->byte_tx_cb().set([this, i](u8 data) { serial_transmit(i * 2 + 1, data); });
	}
}

static INPUT_PORTS_START(ds90tl)
INPUT_PORTS_END

ROM_START(ds90tl)
	ROM_REGION(0x18b600, "firmware", 0)
	ROM_LOAD("mneng3.sys", 0, 0x18b600, CRC(5275e52d) SHA1(df36a007dd3da3b6dbacf96318787e5e07d7f378))
ROM_END

} // anonymous namespace

COMP(1992, ds90tl, 0, 0, ds90tl, ds90tl, ds90tl_state, empty_init,
	"Digital Equipment Corporation", "DECserver 90TL (MNENG3 bring-up)", MACHINE_NOT_WORKING | MACHINE_NO_SOUND_HW)
