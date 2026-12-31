/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
// Modified for Cevik. See CEVIK.md.

#ifndef TRACEREADER_H
#define TRACEREADER_H

#include <cstring>
#include <memory>
#include <numeric>
#include <string>
#include <type_traits>

#include "instruction.h"
#include "util/detect.h"

namespace champsim
{
class tracereader
{
  static uint64_t instr_unique_id; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
  struct reader_concept {
    virtual ~reader_concept() = default;
    virtual ooo_model_instr operator()() = 0;
    virtual void read_into(ooo_model_instr& slot) = 0;
    [[nodiscard]] virtual bool eof() const = 0;
    virtual uint64_t fill(ooo_model_instr* ring, uint64_t mask, uint64_t begin, uint64_t end, uint64_t& next_id) = 0;
  };

  template <typename T>
  struct reader_model final : public reader_concept {
    T intern_;
    reader_model(T&& val) : intern_(std::move(val)) {}

    template <typename U>
    using has_eof = decltype(std::declval<U>().eof());

    ooo_model_instr operator()() override { return intern_(); }

    template <typename U>
    using has_read_into = decltype(std::declval<U>().read_into(std::declval<ooo_model_instr&>()));
    void read_into(ooo_model_instr& slot) override
    {
      if constexpr (champsim::is_detected_v<has_read_into, T&>)
        intern_.read_into(slot);
      else
        slot = intern_();
    }
    uint64_t fill(ooo_model_instr* ring, uint64_t mask, uint64_t begin, uint64_t end, uint64_t& next_id) override
    {
      while (begin < end && !reader_model::eof()) {
        auto& slot = ring[begin++ & mask];
        reader_model::read_into(slot);
        slot.instr_id = next_id++;
      }
      return begin;
    }
    [[nodiscard]] bool eof() const override
    {
      if constexpr (champsim::is_detected_v<has_eof, T>) {
        return intern_.eof();
      }
      return false; // If an eof() member function is not provided, assume the trace never ends.
    }
  };

  std::unique_ptr<reader_concept> pimpl_;

public:
  template <typename T, std::enable_if_t<!std::is_same_v<tracereader, std::decay_t<T>>, bool> = true>
  tracereader(T&& val) : pimpl_(std::make_unique<reader_model<std::decay_t<T>>>(std::move(val)))
  {
  }

  auto operator()()
  {
    auto retval = (*pimpl_)();
    retval.instr_id = instr_unique_id++;
    return retval;
  }

  void read_into(ooo_model_instr& slot)
  {
    pimpl_->read_into(slot);
    slot.instr_id = instr_unique_id++;
  }

  [[nodiscard]] auto eof() const { return pimpl_->eof(); }

  // Fills the positions [begin, end) of the ring and returns the position that was reached
  uint64_t fill(ooo_model_instr* ring, uint64_t mask, uint64_t begin, uint64_t end) { return pimpl_->fill(ring, mask, begin, end, instr_unique_id); }
};

template <typename T, typename F>
class bulk_tracereader
{
  static_assert(std::is_trivial_v<T>);
  static_assert(std::is_standard_layout_v<T>);

  uint8_t cpu;
  F trace_file;

  constexpr static std::size_t buffer_size = 128;
  constexpr static std::size_t refresh_thresh = 1;
  std::array<T, buffer_size> records{}; // raw records; the instruction object is constructed directly in its final place
  std::size_t records_begin = 0, records_end = 0;

public:
  ooo_model_instr operator()()
  {
    ooo_model_instr r;
    read_into(r);
    return r;
  }
  void read_into(ooo_model_instr& slot);

  bulk_tracereader(uint8_t cpu_idx, std::string tf) : cpu(cpu_idx), trace_file(tf) {}
  bulk_tracereader(uint8_t cpu_idx, F&& file) : cpu(cpu_idx), trace_file(std::move(file)) {}

  [[nodiscard]] bool eof() const { return trace_file.eof() && (records_end - records_begin) <= refresh_thresh; }
};

template <typename T, typename F>
void bulk_tracereader<T, F>::read_into(ooo_model_instr& slot)
{
  if (records_end - records_begin <= refresh_thresh) {
    for (std::size_t i = 0; records_begin + i < records_end; ++i)
      records[i] = records[records_begin + i];
    records_end -= records_begin;
    records_begin = 0;

    std::array<char, (buffer_size - refresh_thresh) * sizeof(T)> raw_buf;
    trace_file.read(std::data(raw_buf), std::size(raw_buf));
    const auto bytes_read = static_cast<std::size_t>(trace_file.gcount());
    const auto num_records = bytes_read / sizeof(T);
    std::memcpy(static_cast<void*>(std::data(records) + records_end), std::data(raw_buf), num_records * sizeof(T));
    records_end += num_records;
  }

  ::new (static_cast<void*>(&slot)) ooo_model_instr{cpu, records[records_begin]};
  ++records_begin;
  slot.branch_target =
      (slot.is_branch && slot.branch_taken && records_begin < records_end) ? champsim::address{records[records_begin].ip} : champsim::address{};
}

std::string get_fptr_cmd(std::string_view fname);

} // namespace champsim

champsim::tracereader get_tracereader(const std::string& fname, uint8_t cpu, bool is_cloudsuite, bool repeat);

#endif
