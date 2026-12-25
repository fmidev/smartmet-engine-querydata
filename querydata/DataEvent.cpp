#include "DataEvent.h"
#include <macgyver/Exception.h>
#include <utility>

namespace SmartMet
{
namespace Engine
{
namespace Querydata
{
namespace
{
void call(const DataListener& listener, const DataEvent& event)
{
  // A failing listener must not disturb data loading or the other listeners
  try
  {
    listener(event);
  }
  catch (...)
  {
    Fmi::Exception ex(BCP, "Querydata data listener failed", nullptr);
    ex.addParameter("Producer", event.producer);
    ex.addParameter("Path", event.path.string());
    ex.printError();
  }
}
}  // namespace

// ----------------------------------------------------------------------
/*!
 * \brief Register a listener and return a token for removing it
 *
 * If replay is true, the listener is first sent an Added event for all
 * currently loaded data. Events from loading threads may arrive during the
 * replay, hence the listener may see the same model more than once.
 */
// ----------------------------------------------------------------------

std::size_t DataNotifier::add(DataListener listener, bool replay)
{
  try
  {
    if (!listener)
      throw Fmi::Exception(BCP, "Cannot register an empty querydata listener");

    std::size_t token = 0;
    Replayer replayer;
    {
      std::scoped_lock lock(itsMutex);
      token = itsNextToken++;
      auto listeners = std::make_shared<Listeners>(*itsListeners.load());
      listeners->emplace(token, listener);
      itsListeners.store(listeners);
      replayer = itsReplayer;
    }

    if (replay && replayer)
    {
      for (const auto& event : replayer())
        call(listener, event);
    }

    return token;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Failed to add querydata listener");
  }
}

void DataNotifier::remove(std::size_t token)
{
  {
    std::scoped_lock lock(itsMutex);
    auto listeners = std::make_shared<Listeners>(*itsListeners.load());
    listeners->erase(token);
    itsListeners.store(listeners);
  }
  std::scoped_lock wait(itsCallMutex);
}

void DataNotifier::clear()
{
  {
    std::scoped_lock lock(itsMutex);
    itsListeners.store(std::make_shared<const Listeners>());
    itsReplayer = nullptr;
  }
  std::scoped_lock wait(itsCallMutex);
}

void DataNotifier::setReplayer(Replayer replayer)
{
  std::scoped_lock lock(itsMutex);
  itsReplayer = std::move(replayer);
}

void DataNotifier::notify(const DataEvents& events) const
{
  if (events.empty())
    return;

  const auto listeners = itsListeners.load();
  for (const auto& event : events)
  {
    for (const auto& token_listener : *listeners)
    {
      std::scoped_lock lock(itsCallMutex);
      const auto current = itsListeners.load();
      if (current->find(token_listener.first) != current->end())
        call(token_listener.second, event);
    }
  }
}

}  // namespace Querydata
}  // namespace Engine
}  // namespace SmartMet
