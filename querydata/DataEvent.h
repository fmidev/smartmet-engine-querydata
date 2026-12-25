// ======================================================================
/*!
 * \brief Notifications on data added to or removed from the engine
 *
 * Plugins may register a listener to be told when models are added or
 * removed, for example to precalculate products for new data. Listeners are
 * called from the engine's data loading threads after the repository lock has
 * been released. A listener must return quickly, typically by just copying the
 * event into its own queue: the engine does not continue loading data until
 * all listeners have returned.
 */
// ======================================================================

#pragma once

#include "Producer.h"
#include <macgyver/AtomicSharedPtr.h>
#include <macgyver/DateTime.h>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
struct DataEvent
{
  enum class Type
  {
    Added,
    Removed
  };

  Type type = Type::Added;
  Producer producer;
  Fmi::DateTime origintime{Fmi::DateTime::NOT_A_DATE_TIME};
  std::filesystem::path path;

  // hash_value() of the model added or removed
  std::size_t hash = 0;

  // Engine::getModelHashValue(producer).hash after the change, which equals
  // hash_value(Engine::get(producer)). Zero if the producer has no data left.
  std::size_t latest_hash = 0;
};

using DataEvents = std::vector<DataEvent>;
using DataListener = std::function<void(const DataEvent& event)>;

// Thread safe registry of listeners. The listeners are kept in an immutable map
// which is replaced whenever a listener is added or removed. Listeners are called
// one at a time. A listener is not running anymore when remove() or clear()
// returns, hence they must not be called while holding a lock the listener takes.

class DataNotifier
{
 public:
  // Produces Added events for all data currently loaded
  using Replayer = std::function<DataEvents()>;

  std::size_t add(DataListener listener, bool replay);
  void remove(std::size_t token);
  void clear();

  void setReplayer(Replayer replayer);

  void notify(const DataEvents& events) const;

 private:
  using Listeners = std::map<std::size_t, DataListener>;

  std::mutex itsMutex;  // serializes modifications

  // Held while a listener is called, so that a listener is not running anymore once it has been
  // removed. Recursive since a listener may remove itself.
  mutable std::recursive_mutex itsCallMutex;

  Fmi::AtomicSharedPtr<const Listeners> itsListeners{std::make_shared<const Listeners>()};
  std::size_t itsNextToken = 1;
  Replayer itsReplayer;
};

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet
