// libFuzzer target: bytes from an upstream connection, split into arbitrary reads.
// DoT/TCP length-prefixed framing (StreamDeframer) and the DoH HTTP/1.1 response
// parser (HttpResponseParser) must never overrun their buffers.

#include <fuzzer/FuzzedDataProvider.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "upstream/framing.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider fdp(data, size);
  const size_t frameCap = fdp.ConsumeIntegralInRange<size_t>(16, 4096);
  const size_t outCap = fdp.ConsumeIntegralInRange<size_t>(0, 4096);
  const size_t maxBody = fdp.ConsumeIntegralInRange<size_t>(0, 4096);
  const bool http = fdp.ConsumeBool();

  std::vector<uint8_t> buf(frameCap);
  std::vector<uint8_t> out(outCap + 1);
  upstream::StreamDeframer deframer(buf.data(), buf.size());
  upstream::HttpResponseParser parser(buf.data(), buf.size(), maxBody);

  while (fdp.remaining_bytes() > 0) {
    const size_t n = fdp.ConsumeIntegralInRange<size_t>(1, 512);
    const std::vector<uint8_t> chunk = fdp.ConsumeBytes<uint8_t>(n);
    if (chunk.empty()) break;  // the transports never feed an empty (null) read
    if (http) {
      const auto st = parser.feed(chunk.data(), chunk.size());
      if (st == upstream::HttpResponseParser::State::kComplete) {
        uint16_t id = 0;
        (void)parser.tooBigId(id);
        const uint8_t* body = parser.body();
        size_t sum = 0;
        for (size_t i = 0; i < parser.bodyLen(); ++i) sum += body[i];  // must stay inside buf
        (void)sum;
        parser.reset();
      } else if (st == upstream::HttpResponseParser::State::kError) {
        parser.reset();
      }
    } else {
      if (!deframer.feed(chunk.data(), chunk.size())) {
        deframer.reset();
        continue;
      }
      while (deframer.next(out.data(), outCap) != 0) {
      }
      uint16_t id = 0;
      while (deframer.takeDropped(id)) {
      }
      if (deframer.failed()) deframer.reset();
    }
  }
  return 0;
}
