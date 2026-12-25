// ======================================================================
/*!
 * \brief Data events sent when files appear in and disappear from a
 *        watched directory
 *
 * The test writes its own configuration into a temporary directory so that
 * the producer list of the other engine tests is not affected.
 */
// ======================================================================

#include "../querydata/DataEvent.h"
#include "Engine.h"
#include <fmt/format.h>
#include <regression/tframe.h>
#include <spine/Options.h>
#include <spine/Reactor.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using SmartMet::Engine::Querydata::DataEvent;

namespace fs = std::filesystem;

std::shared_ptr<SmartMet::Engine::Querydata::Engine> qengine;
fs::path datadir;

const fs::path testfile =
    "/usr/share/smartmet/test/data/pal/200808050933_pal_skandinavia_pinta.sqd";

namespace
{
class EventLog
{
 public:
  void add(const DataEvent& event)
  {
    std::scoped_lock lock(itsMutex);
    itsEvents.push_back(event);
    itsCondition.notify_all();
  }

  // Wait until an event of the given type arrives
  bool wait(DataEvent::Type type, DataEvent& result)
  {
    std::unique_lock lock(itsMutex);
    return itsCondition.wait_for(lock,
                                 std::chrono::seconds(20),
                                 [&]()
                                 {
                                   for (const auto& e : itsEvents)
                                     if (e.type == type)
                                     {
                                       result = e;
                                       return true;
                                     }
                                   return false;
                                 });
  }

  void clear()
  {
    std::scoped_lock lock(itsMutex);
    itsEvents.clear();
  }

 private:
  std::mutex itsMutex;
  std::condition_variable itsCondition;
  std::vector<DataEvent> itsEvents;
};

EventLog eventlog;

}  // namespace

namespace Tests
{
void added()
{
  eventlog.clear();
  fs::copy_file(testfile, datadir / testfile.filename());

  DataEvent event;
  if (!eventlog.wait(DataEvent::Type::Added, event))
    TEST_FAILED("No Added event received");

  if (event.producer != "dataevent")
    TEST_FAILED("Wrong producer " + event.producer);
  if (event.path != datadir / testfile.filename())
    TEST_FAILED("Wrong path " + event.path.string());
  if (event.latest_hash == 0 || event.latest_hash != qengine->getModelHashValue("dataevent").hash)
    TEST_FAILED("latest_hash differs from getModelHashValue");
  if (event.hash != SmartMet::Engine::Querydata::hash_value(qengine->get("dataevent")))
    TEST_FAILED("hash differs from the model hash");

  TEST_PASSED();
}

void removed()
{
  eventlog.clear();
  fs::remove(datadir / testfile.filename());

  DataEvent event;
  if (!eventlog.wait(DataEvent::Type::Removed, event))
    TEST_FAILED("No Removed event received");

  if (event.path != datadir / testfile.filename())
    TEST_FAILED("Wrong path " + event.path.string());
  if (event.latest_hash != 0)
    TEST_FAILED(fmt::format("latest_hash should be zero when no data is left, got {}",
                            event.latest_hash));

  TEST_PASSED();
}

void removal_waits()
{
  std::atomic<bool> entered{false};
  std::atomic<bool> finished{false};
  auto token = qengine->addDataListener(
      [&](const DataEvent& /* event */)
      {
        entered = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        finished = true;
      },
      false);

  fs::copy_file(testfile, datadir / testfile.filename());
  for (int i = 0; i < 2000 && !entered; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  qengine->removeDataListener(token);

  if (!entered)
    TEST_FAILED("The listener was not called");
  if (!finished)
    TEST_FAILED("The listener was still running after its removal");

  TEST_PASSED();
}

class tests : public tframe::tests
{
  const char* error_message_prefix() const override { return "\n\t"; }
  void test() override
  {
    TEST(added);
    TEST(removed);
    TEST(removal_waits);
  }
};

}  // namespace Tests

int main()
{
  char tmpl[] = "/tmp/qengine-dataevent-XXXXXX";
  if (mkdtemp(tmpl) == nullptr)
  {
    std::cerr << "mkdtemp failed\n";
    return 1;
  }
  const fs::path tmpdir = tmpl;
  datadir = tmpdir / "data";
  fs::create_directory(datadir);

  const auto libfile = fs::absolute("../querydata.so");

  {
    std::ofstream out(tmpdir / "reactor.conf");
    out << "quiet = true;\ndefaultlogging = false;\n"
        << "engines: { querydata: { libfile = \"" << libfile.string()
        << "\"; configfile = \"querydata.conf\"; }; };\nplugins: { };\n";
  }
  {
    std::ofstream out(tmpdir / "querydata.conf");
    out << "verbose = false;\nproducers = [\"dataevent\"];\n"
        << "dataevent: { directory = \"" << datadir.string() << "\";\n"
        << "  pattern = \".*\\\\.sqd$\"; forecast = true; type = \"grid\";\n"
        << "  leveltype = \"surface\"; number_to_keep = 2; refresh_interval_secs = 1; };\n";
  }

  int result = 1;
  {
    SmartMet::Spine::Options opts;
    opts.configfile = (tmpdir / "reactor.conf").string();
    opts.parseConfig();

    SmartMet::Spine::Reactor reactor(opts);
    reactor.init();
    qengine = reactor.getEngine<SmartMet::Engine::Querydata::Engine>("Querydata", nullptr);

    auto token = qengine->addDataListener([](const DataEvent& e) { eventlog.add(e); });

    std::cout << "\nQuerydata data event tester\n===========================\n";
    Tests::tests t;
    result = t.run();

    qengine->removeDataListener(token);
    qengine.reset();
    reactor.shutdown();
  }

  fs::remove_all(tmpdir);
  return result;
}
