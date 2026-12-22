/**@file
 * This header file is part of the I/O library; it contains the CAN bus
 * declarations for macOS.
 *
 * macOS has no CAN subsystem: no PF_CAN socket family and no network interfaces
 * to name, so the Linux implementation in <lely/io2/linux/can.hpp> has nothing
 * to sit on. Rather than leave the platform without the type names every
 * consumer uses, this header supplies CanController and CanChannel with the same
 * construction signatures, implemented on the virtual CAN bus in
 * <lely/io2/vcan.hpp>.
 *
 * The consequence is worth stating plainly: a CanController built here does not
 * talk to the interface it is named after, because no such interface exists.
 * Frames go to the virtual bus, which is what the CANopen test and simulation
 * tools already use. Code that needs real traffic on macOS has to reach a bus
 * through user space -- an SLCAN adapter, or a remote socketcand -- and that
 * backend would sit behind this same interface.
 *
 * @copyright 2016-2020 Lely Industries N.V.
 *
 * @par Licence
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not
 * use this file except in compliance with the License. You may obtain a copy of
 * the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
 * License for the specific language governing permissions and limitations under
 * the License.
 */

#ifndef LELY_IO2_MACOS_CAN_HPP_
#define LELY_IO2_MACOS_CAN_HPP_

// for io::Poll -- without it the CanChannel constructors below resolve Poll to lely::ev::Poll, which
// has no get_ctx()
#include <lely/io2/posix/poll.hpp>
#include <lely/io2/sys/clock.hpp>
#include <lely/io2/sys/io.hpp>
#include <lely/io2/vcan.hpp>

#include <cstddef>
#include <string>
#include <utility>

namespace lely {
namespace io {

/**
 * A CAN controller. On macOS this is a virtual bus; see the note above. The
 * interface name is accepted and remembered so callers can report it, but it
 * does not select anything.
 */
class CanController : public VirtualCanController {
 public:
  explicit CanController(const char* name, CanBusFlag flags = CanBusFlag::MASK,
                         int nominal = 0, int data = 0,
                         CanState state = CanState::ACTIVE)
      : VirtualCanController(clock_monotonic, flags, nominal, data, state),
        name_(name ? name : "") {}

  CanController(const char* name, int nominal, int data = 0)
      : CanController(name, CanBusFlag::MASK, nominal, data) {}

  CanController(const CanController&) = delete;
  CanController& operator=(const CanController&) = delete;

  CanController(CanController&& other) noexcept
      : VirtualCanController(::std::move(other)),
        name_(::std::move(other.name_)) {}

  /// The interface name this controller was constructed with.
  const ::std::string& name() const noexcept { return name_; }

 private:
  ::std::string name_;
};

/// A CAN channel. On macOS this is attached to a virtual bus.
class CanChannel : public VirtualCanChannel {
 public:
  CanChannel(Poll& poll, ev_exec_t* exec, ::std::size_t rxlen = 0)
      : VirtualCanChannel(poll.get_ctx(), exec, rxlen) {}

  CanChannel(Poll& poll, ev::Executor& exec, ::std::size_t rxlen = 0)
      : VirtualCanChannel(poll.get_ctx(), exec, rxlen) {}

  CanChannel(const CanChannel&) = delete;
  CanChannel& operator=(const CanChannel&) = delete;

  CanChannel(CanChannel&& other) noexcept
      : VirtualCanChannel(::std::move(other)) {}
};

}  // namespace io
}  // namespace lely

#endif  // !LELY_IO2_MACOS_CAN_HPP_
