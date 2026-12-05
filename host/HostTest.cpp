// Host-side test program for the portable FLEX/Ambient code (built by host/build_and_test.cmd).
//
//   HostTest                                  run the self-test
//   HostTest dump <unixSeconds> <frameCount>  print the frames the broadcast scheduler produces,
//                                             starting with the first frame at or after the given
//                                             time: "<frameIndex> <hex D-space bits> <message>"

#include "SelfTest.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/TimeSyncSource.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

int32_t dumpFrames(int64_t unixSeconds, int64_t frameCount) {
  TimeSyncSource timeSyncSource;
  BroadcastScheduler scheduler;
  scheduler.addRecordSource(&timeSyncSource);

  FlexFrameTime frameTime = FlexFrameTime::firstStartingAtOrAfter(unixSeconds * 1000);
  for (int64_t i = 0; i < frameCount; ++i, frameTime = frameTime.next()) {
    FlexFrameBuilder::FrameBits bits;
    scheduler.getFrameBits(frameTime, bits);
    std::printf("%lld ", static_cast<long long>(frameTime.frameIndex()));
    for (uint8_t byte : bits)
      std::printf("%02x", byte);
    std::printf(" %s\n", scheduler.lastDataMessage().c_str());
  }
  return 0;
}

} // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::strcmp(argv[1], "dump") == 0)
    return dumpFrames(std::strtoll(argv[2], nullptr, 10), std::strtoll(argv[3], nullptr, 10));
  if (argc != 1) {
    std::fprintf(stderr, "usage: HostTest [dump <unixSeconds> <frameCount>]\n");
    return 2;
  }
  return runSelfTest() ? 0 : 1;
}
