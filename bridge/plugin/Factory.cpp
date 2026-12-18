// The one factory of Bridge.vst3: every bridge plug-in lives in this one library, so that a Maschine process has one
// ClockShare (Task 4). FX Loop and Setup join here later.
#include "plugin/Receiver.h"

#include "public.sdk/source/main/pluginfactory.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

BEGIN_FACTORY_DEF("Maschine Lab", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(bridge::receiver::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "Bridge Receiver", 0, "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString,
           bridge::receiver::Receiver::createInstance)

END_FACTORY
