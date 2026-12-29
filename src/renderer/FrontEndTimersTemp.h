#pragma once
// temporary measurement, not for commit
#include <chrono>
struct feTimer_t { long long ns[8]; long long n[8]; long long items[8]; };
enum { FT_PORTALS, FT_PORTAL_ENT, FT_PORTAL_LIGHT, FT_LIGHTSURF, FT_LIGHTSURF_WAVE, FT_SCISSOR, FT_MD5, FT_MD5_JOINTS, FT_MD5_SKIN, FT_AMBIENT, FT_WALK, FT_PENDING, FT_MODELS, FT_OCC, FT_CAL_AMBIENT, FT_CAL_INTER, FT_V_TEST, FT_V_FRUSTUM, FT_V_PROJ, FT_V_LIGHT, FT_V_PBR, FT_V_VOL, FT_COUNT };
extern feTimer_t feTimers[FT_COUNT];
int R_FeTimerMode( void );
struct feScope_t {
	int which, items; std::chrono::steady_clock::time_point start; bool open;
	feScope_t( int w, int i = 0 ) : which( w ), items( i ), start( std::chrono::steady_clock::now() ), open( true ) {}
	void Stop( void ) { if ( !open ) { return; } open = false; const int m = R_FeTimerMode(); feTimers[which].ns[m] += std::chrono::duration_cast<std::chrono::nanoseconds>( std::chrono::steady_clock::now() - start ).count(); feTimers[which].n[m]++; feTimers[which].items[m] += items; }
	~feScope_t() { Stop(); }
};
