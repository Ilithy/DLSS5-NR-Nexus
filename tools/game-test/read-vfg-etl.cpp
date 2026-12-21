/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "tdh.lib")

namespace {

constexpr GUID NEXUS{0xc00e8f13, 0xa380, 0x4f1c, {0xb7, 0x63, 0x76, 0x5f, 0x85, 0x2b, 0x4e, 0x1f}};
constexpr GUID DXGI{0xca11c036, 0x0102, 0x4a2d, {0xa6, 0xad, 0xf0, 0x3c, 0xfe, 0xd5, 0xd3, 0xc9}};
constexpr char NEXUS_XML[] = "{c00e8f13-a380-4f1c-b763-765f852b4e1f}";
constexpr char DXGI_XML[] = "{ca11c036-0102-4a2d-a6ad-f03cfed5d3c9}";
constexpr char ETW_XML[] = "{9e814aad-3204-11d2-9a82-006008a86939}";

[[noreturn]] void Fail(std::string_view operation, unsigned long status) {
  throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(status) + ")");
}

bool IsVfgTask(std::wstring_view name) {
  return name == L"StandaloneVfgDx12Present" || name == L"StandaloneVfgDx12Work"
      || name == L"StandaloneVfgSdkRun" || name == L"StandaloneVfgPresentFenceSignal"
      || name == L"Dx11ApplicationPresent" || name == L"Dx12ApplicationPresent"
      || name == L"StandaloneXeFGNrCopy11"
      || name == L"StandaloneVfgIntake" || name == L"StandaloneVfgBorrowedCleanPack"
      || name == L"StandaloneVfgRemainingHandoff" || name == L"StandaloneVfgOrdinalObservation"
      || name == L"StandaloneVfgBaseCopyAtPresent" || name == L"StandaloneVfgOutputPrepare"
      || name == L"StandaloneVfgOutputChoice" || name == L"FrameGpuStages"
      || name == L"StandaloneVfgFlipMeterRequest" || name == L"StandaloneVfgFlipMeter"
      || name == L"StandaloneVfgDynamicGroup" || name == L"StandaloneVfgDynamicWindow";
}

void AppendXml(std::string& xml, std::wstring_view value) {
  if (value.empty()) return;
  const int length = static_cast<int>(value.size());
  const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, nullptr, 0, nullptr, nullptr);
  if (size == 0) Fail("UTF-16 to UTF-8", GetLastError());
  std::string utf8(size, '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, utf8.data(), size, nullptr, nullptr) != size) {
    Fail("UTF-16 to UTF-8", GetLastError());
  }
  for (const unsigned char ch : utf8) {
    switch (ch) {
      case '&': xml += "&amp;"; break;
      case '<': xml += "&lt;"; break;
      case '>': xml += "&gt;"; break;
      case '"': xml += "&quot;"; break;
      case '\r': xml += "&#13;"; break;
      case '\n': xml += "&#10;"; break;
      case '\t': xml += "&#9;"; break;
      default:
        if (ch < 0x20) throw std::runtime_error("An ETW field contains an invalid XML character");
        xml += static_cast<char>(ch);
        break;
    }
  }
}

template <typename T>
T ReadScalar(const BYTE* data, size_t offset) {
  T value;
  std::memcpy(&value, data + offset, sizeof(value));
  return value;
}

struct Reader {
  ULONG pid;
  TRACE_LOGFILE_HEADER header{};
  FILE* output = nullptr;
  bool failed = false;
  size_t nexus_events = 0, dxgi_events = 0;
  std::vector<BYTE> metadata;
  std::vector<wchar_t> formatted = std::vector<wchar_t>(256);
  std::string xml;

  void Write(std::string_view bytes) const {
    if (std::fwrite(bytes.data(), 1, bytes.size(), output) != bytes.size()) Fail("Writing XML", errno);
  }

  void BeginEvent(const EVENT_HEADER& event, const char* guid, std::wstring_view task) {
    xml = "<Event><System><Provider Guid=\"";
    xml += guid;
    xml += "\"/><EventID>" + std::to_string(event.EventDescriptor.Id) + "</EventID><Opcode>"
        + std::to_string(event.EventDescriptor.Opcode) + "</Opcode><TimeCreated RawTime=\""
        + std::to_string(event.TimeStamp.QuadPart) + "\"/><Execution ProcessID=\""
        + std::to_string(event.ProcessId) + "\" ThreadID=\"" + std::to_string(event.ThreadId)
        + "\"/></System><RenderingInfo><Task>";
    AppendXml(xml, task);
    xml += "</Task></RenderingInfo><EventData>";
  }

  void EndEvent() {
    xml += "</EventData></Event>\n";
    Write(xml);
  }

  void WriteHeader(const wchar_t* path) {
    // The first buffer of these x64 ETLs has a 72-byte buffer header and a
    // 32-byte system record header. OpenTrace supplies the scalar fields;
    // read the first record only for its raw identity and trailing name.
    constexpr size_t record_start = 72;
    constexpr size_t payload_start = record_start + 32;
    std::array<BYTE, payload_start + sizeof(TRACE_LOGFILE_HEADER)> prefix;
    std::unique_ptr<FILE, decltype(&std::fclose)> file(_wfsopen(path, L"rb", _SH_DENYNO), &std::fclose);
    if (file == nullptr) Fail("Reading ETW header", errno);
    if (std::fread(prefix.data(), 1, prefix.size(), file.get()) != prefix.size()) {
      throw std::runtime_error("Truncated ETW file header");
    }
    const auto* data = prefix.data();
    const size_t record_size = ReadScalar<USHORT>(data, record_start + 4);
    if (header.PointerSize != 8 || sizeof(void*) != 8
        || (ReadScalar<ULONG>(data, record_start) & 0xffff0000u) != 0xc0020000u
        || ReadScalar<USHORT>(data, record_start + 6) != 0
        || record_start + record_size < prefix.size() + sizeof(wchar_t)
        || ReadScalar<ULONG>(data, payload_start + offsetof(TRACE_LOGFILE_HEADER, PointerSize)) != header.PointerSize
        || ReadScalar<LONGLONG>(data, payload_start + offsetof(TRACE_LOGFILE_HEADER, PerfFreq)) != header.PerfFreq.QuadPart) {
      throw std::runtime_error("Unsupported or mismatched ETW file header layout");
    }

    std::wstring name;
    bool terminated = false;
    for (size_t offset = prefix.size(); offset + sizeof(wchar_t) <= record_start + record_size; offset += sizeof(wchar_t)) {
      wchar_t ch = 0;
      if (std::fread(&ch, sizeof(ch), 1, file.get()) != 1) throw std::runtime_error("Truncated ETW session name");
      if (ch == L'\0') {
        terminated = true;
        break;
      }
      name += ch;
    }
    if (!terminated) throw std::runtime_error("Unterminated ETW session name");
    EVENT_HEADER identity{};
    identity.ThreadId = ReadScalar<ULONG>(data, record_start + 8);
    identity.ProcessId = ReadScalar<ULONG>(data, record_start + 12);
    identity.TimeStamp.QuadPart = ReadScalar<LONGLONG>(data, record_start + 16);
    BeginEvent(identity, ETW_XML, {});
    xml += "<Data Name=\"PerfFreq\">" + std::to_string(header.PerfFreq.QuadPart)
        + "</Data><Data Name=\"ReservedFlags\">" + std::to_string(header.ReservedFlags)
        + "</Data><Data Name=\"EventsLost\">" + std::to_string(header.EventsLost)
        + "</Data><Data Name=\"BuffersLost\">" + std::to_string(header.BuffersLost)
        + "</Data><Data Name=\"StartTime\">" + std::to_string(header.StartTime.QuadPart)
        + "</Data><Data Name=\"EndTime\">" + std::to_string(header.EndTime.QuadPart)
        + "</Data><Data Name=\"SessionNameString\">";
    AppendXml(xml, name);
    xml += "</Data>";
    EndEvent();
  }

  std::wstring_view MetadataText(ULONG offset, ULONG size) const {
    if (offset == 0) return {};
    if (offset >= size || offset % alignof(wchar_t) != 0) throw std::runtime_error("Invalid TDH string offset");
    const auto* start = reinterpret_cast<const wchar_t*>(metadata.data() + offset);
    const auto* limit = start + (size - offset) / sizeof(wchar_t);
    const auto* end = std::find(start, limit, L'\0');
    if (end == limit) throw std::runtime_error("Unterminated TDH string");
    return {start, static_cast<size_t>(end - start)};
  }

  void Event(EVENT_RECORD& event) {
    const auto& identity = event.EventHeader;
    if (identity.ProcessId != pid) return;
    const auto id = identity.EventDescriptor.Id;
    const bool nexus = IsEqualGUID(identity.ProviderId, NEXUS);
    const bool dxgi = IsEqualGUID(identity.ProviderId, DXGI) && (id == 42 || id == 43 || id == 55 || id == 56);
    if (!nexus && !dxgi) return;

    ULONG size = static_cast<ULONG>(metadata.size());
    auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(metadata.data());
    auto status = TdhGetEventInformation(&event, 0, nullptr, info, &size);
    if (status == ERROR_INSUFFICIENT_BUFFER) {
      metadata.resize(size);
      info = reinterpret_cast<TRACE_EVENT_INFO*>(metadata.data());
      status = TdhGetEventInformation(&event, 0, nullptr, info, &size);
    }
    if (status != ERROR_SUCCESS) Fail("TdhGetEventInformation", status);
    constexpr auto properties_offset = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray);
    if (size < properties_offset || size > metadata.size() || info->TopLevelPropertyCount > info->PropertyCount
        || info->PropertyCount > (size - properties_offset) / sizeof(EVENT_PROPERTY_INFO)) {
      throw std::runtime_error("Invalid TDH property metadata");
    }
    const auto task = MetadataText((info->DecodingSource == DecodingSourceTlg && info->EventNameOffset != 0)
                                       ? info->EventNameOffset : info->TaskNameOffset, size);
    if (nexus && task.empty()) throw std::runtime_error("Nexus event name is unavailable");
    if (nexus && !IsVfgTask(task)) return;
    BeginEvent(identity, nexus ? NEXUS_XML : DXGI_XML, task);

    const ULONG pointer_size = (identity.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) != 0 ? 4u
        : ((identity.Flags & EVENT_HEADER_FLAG_64_BIT_HEADER) != 0 ? 8u : header.PointerSize);
    auto* data = static_cast<BYTE*>(event.UserData);
    auto remaining = event.UserDataLength;
    if (remaining != 0 && data == nullptr) throw std::runtime_error("Missing ETW user data");
    for (ULONG i = 0; i < info->TopLevelPropertyCount; ++i) {
      const auto& property = info->EventPropertyInfoArray[i];
      const auto name = MetadataText(property.NameOffset, size);
      if (name.empty() || remaining == 0 || property.count != 1
          || (property.Flags & (PropertyStruct | PropertyParamLength | PropertyParamCount | PropertyHasCustomSchema)) != 0) {
        throw std::runtime_error("Unsupported or missing scalar ETW property at index " + std::to_string(i));
      }

      const auto format = [&](ULONG* bytes, USHORT* consumed) {
        return TdhFormatProperty(info, nullptr, pointer_size, property.nonStructType.InType, property.nonStructType.OutType,
                                 property.length, remaining, data, bytes, formatted.data(), consumed);
      };
      USHORT consumed = 0;
      auto bytes = static_cast<ULONG>(formatted.size() * sizeof(wchar_t));
      status = format(&bytes, &consumed);
      if (status == ERROR_INSUFFICIENT_BUFFER) {
        formatted.resize((bytes + sizeof(wchar_t) - 1) / sizeof(wchar_t));
        bytes = static_cast<ULONG>(formatted.size() * sizeof(wchar_t));
        status = format(&bytes, &consumed);
      }
      if (status != ERROR_SUCCESS) Fail("TdhFormatProperty index " + std::to_string(i), status);
      if (consumed == 0 || consumed > remaining || bytes > formatted.size() * sizeof(wchar_t)) {
        throw std::runtime_error("Invalid TDH property size at index " + std::to_string(i));
      }
      const auto limit = formatted.begin() + bytes / sizeof(wchar_t);
      const auto end = std::find(formatted.begin(), limit, L'\0');
      if (end == limit) throw std::runtime_error("Unterminated formatted TDH property");
      xml += "<Data Name=\"";
      AppendXml(xml, name);
      xml += "\">";
      AppendXml(xml, {formatted.data(), static_cast<size_t>(end - formatted.begin())});
      xml += "</Data>";
      data += consumed;
      remaining -= consumed;
    }
    if (remaining != 0) throw std::runtime_error("Unconsumed ETW payload: " + std::to_string(remaining) + " bytes");
    EndEvent();
    if (nexus) ++nexus_events;
    if (dxgi) ++dxgi_events;
  }
};

void WINAPI OnEvent(PEVENT_RECORD event) noexcept {
  auto& reader = *static_cast<Reader*>(event->UserContext);
  if (reader.failed) return;
  try {
    reader.Event(*event);
  } catch (const std::exception& error) {
    const auto& h = event->EventHeader;
    std::fprintf(stderr, "ETW provider %08lx event %u/%u PID %lu TID %lu raw %lld: %s\n",
                 h.ProviderId.Data1, static_cast<unsigned>(h.EventDescriptor.Id), static_cast<unsigned>(h.EventDescriptor.Opcode),
                 h.ProcessId, h.ThreadId, h.TimeStamp.QuadPart, error.what());
    reader.failed = true;
  } catch (...) {
    std::fputs("Unexpected failure in ETW event callback\n", stderr);
    reader.failed = true;
  }
}

ULONG WINAPI OnBuffer(PEVENT_TRACE_LOGFILEW trace) noexcept {
  const auto* reader = static_cast<const Reader*>(trace->Context);
  return reader != nullptr && reader->failed ? FALSE : TRUE;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 4) {
    std::fputs("Usage: read-vfg-etl <etl> <pid> <output.xml>\n", stderr);
    return 2;
  }
  const std::wstring_view pid_text(argv[2]);
  if (pid_text.empty() || pid_text.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
    std::fputs("Invalid decimal PID\n", stderr);
    return 2;
  }
  errno = 0;
  const auto pid = std::wcstoul(argv[2], nullptr, 10);
  if (errno == ERANGE || pid == 0) {
    std::fputs("PID out of range\n", stderr);
    return 2;
  }

  auto handle = INVALID_PROCESSTRACE_HANDLE;
  try {
    Reader reader{.pid = pid};
    EVENT_TRACE_LOGFILEW logfile{};
    logfile.LogFileName = argv[1];
    logfile.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    logfile.EventRecordCallback = OnEvent;
    logfile.BufferCallback = OnBuffer;
    logfile.Context = &reader;
    handle = OpenTraceW(&logfile);
    if (handle == INVALID_PROCESSTRACE_HANDLE) Fail("OpenTraceW", GetLastError());
    reader.header = logfile.LogfileHeader;

    FILE* file = nullptr;
    const auto opened = _wfopen_s(&file, argv[3], L"wbx");
    if (opened != 0) Fail("Creating new XML output", opened);
    std::unique_ptr<FILE, decltype(&std::fclose)> output(file, &std::fclose);
    reader.output = output.get();
    reader.Write("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                 "<Events xmlns=\"http://schemas.microsoft.com/win/2004/08/events/event\">\n");
    reader.WriteHeader(argv[1]);
    const auto processed = ProcessTrace(&handle, 1, nullptr, nullptr);
    const auto closed = CloseTrace(handle);
    handle = INVALID_PROCESSTRACE_HANDLE;
    if (reader.failed) return 1;
    if (processed != ERROR_SUCCESS) Fail("ProcessTrace", processed);
    if (closed != ERROR_SUCCESS) Fail("CloseTrace", closed);
    reader.Write("</Events>\n");
    if (std::fclose(output.release()) != 0) Fail("Flushing XML output", errno);
    std::fprintf(stderr, "PID %lu: %zu Nexus and %zu DXGI events\n", pid, reader.nexus_events, reader.dxgi_events);
    return 0;
  } catch (const std::exception& error) {
    if (handle != INVALID_PROCESSTRACE_HANDLE) CloseTrace(handle);
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
