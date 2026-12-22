#pragma once

#ifdef FATE_EXTRA_TRACY

// Our detours are installed at init_device, before the swapchain starts the
// manual-lifetime Tracy profiler; keep every Tracy call harmless until then.
#include <tracy/Tracy.hpp>

#ifdef TRACY_ENABLE

#undef TracyIsConnected
#define TracyIsConnected (TracyIsStarted && tracy::GetProfiler().IsConnected())

#undef ZoneScopedN
#define ZoneScopedN( name ) SuppressVarShadowWarning( ZoneNamedN( ___tracy_scoped_zone, name, TracyIsStarted ) )

#undef TracyPlot
#define TracyPlot( name, val ) do { if( TracyIsStarted ) tracy::Profiler::PlotData( name, val ); } while( 0 )

#undef TracyMessage
#define TracyMessage( txt, size ) do { if( TracyIsStarted ) tracy::Profiler::LogString( tracy::MessageSourceType::User, tracy::MessageSeverity::Info, 0, TRACY_CALLSTACK, size, txt ); } while( 0 )

#endif

#endif
