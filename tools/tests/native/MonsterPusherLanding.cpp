// Runs the production idPhysics_Monster::Evaluate on a flat pusher (#326).
// monster_pusher_landing.py fills in the method twice: as it is, and without
// the landing rule, so every case can also show what the rule changed.
#include <cmath>
#include <cstdio>

static int checks = 0, failures = 0;
#define CHECK( condition, ... ) do { checks++; if ( !( condition ) ) { failures++; printf( "FAIL %d: ", __LINE__ ); printf( __VA_ARGS__ ); printf( "\n" ); } } while ( 0 )

struct idVec3 {
	float x, y, z;
	idVec3( void ) : x( 0 ), y( 0 ), z( 0 ) {}
	idVec3( float a, float b, float c ) : x( a ), y( b ), z( c ) {}
	void Zero( void ) { x = y = z = 0.0f; }
	float LengthSqr( void ) const { return x * x + y * y + z * z; }
	float Length( void ) const { return sqrtf( LengthSqr() ); }
	float ToYaw( void ) const { return 0.0f; }
	const char *ToString( int ) const { return ""; }
	idVec3 operator+( const idVec3 &b ) const { return idVec3( x + b.x, y + b.y, z + b.z ); }
	idVec3 operator-( const idVec3 &b ) const { return idVec3( x - b.x, y - b.y, z - b.z ); }
	idVec3 operator-( void ) const { return idVec3( -x, -y, -z ); }
	idVec3 operator*( float s ) const { return idVec3( x * s, y * s, z * s ); }
	idVec3 operator/( float s ) const { return *this * ( 1.0f / s ); }
	float operator*( const idVec3 &b ) const { return x * b.x + y * b.y + z * b.z; }
	idVec3 &operator+=( const idVec3 &b ) { return *this = *this + b; }
	idVec3 &operator-=( const idVec3 &b ) { return *this = *this - b; }
	idVec3 &operator*=( float s ) { return *this = *this * s; }
	bool operator==( const idVec3 &b ) const { return x == b.x && y == b.y && z == b.z; }
	bool operator!=( const idVec3 &b ) const { return !( *this == b ); }
};
static idVec3 operator*( float s, const idVec3 &v ) { return v * s; }
static const idVec3 vec3_origin, vec3_zero;

struct idMat3 { idVec3 row; const idVec3 &operator[]( int ) const { return row; } };
static idVec3 operator*( const idVec3 &v, const idMat3 & ) { return v; }
struct idMath { static float AngleNormalize180( float a ) { return a; } };
template<class T> static T Min( T a, T b ) { return a < b ? a : b; }
template<class T> static T Max( T a, T b ) { return a > b ? a : b; }
#define MS2SEC( ms ) ( ( ms ) * 0.001f )

static const float CONTACT_EPSILON = 0.25f;
enum monsterMoveResult_t { MM_OK, MM_SLIDING, MM_BLOCKED, MM_STEPPED, MM_FALLING };
struct contactInfo_t { idVec3 normal; };
struct trace_t { float fraction; contactInfo_t c; };
struct monsterPState_t { int atRest; bool onGround; idVec3 origin, velocity, localOrigin, pushVelocity, lastPushVelocity; };

struct idEntity {
	struct idStr { const char *c_str( void ) const { return "monster"; } } name;
	int GetClassType( void ) const { return 0; }
	bool IsType( int ) const { return false; }
	void GetMasterPosition( idVec3 &, idMat3 & ) const {}
	void Collide( const trace_t &, const idVec3 & ) {}
};
const int MOVETYPE_FLY = 1;
struct idAI : idEntity { struct { int moveType; } move; static int GetClassType( void ) { return 0; } };
struct idClipModel {
	idMat3 axis;
	const idMat3 &GetAxis( void ) const { return axis; }
	void Link( idEntity *, int, const idVec3 &, const idMat3 & ) {}
	void Unlink( void ) {}
};
static struct { void Warning( const char *, ... ) {} } gameLocal;

// The world is one endless floor across the gravity direction. It is the pusher.
struct World {
	idVec3 up, side;
	float floor = 0.0f;
};

template<bool WITH_RULE>
class idPhysics_Monster {
public:
	World *world;
	monsterPState_t current;
	idVec3 gravityNormal, gravityVector, delta, knockbackVelocity;
	idEntity entity, *self = &entity, *masterEntity = nullptr, *blockingEntity = nullptr;
	idClipModel clip, *clipModel = &clip;
	float masterYaw = 0, masterDeltaYaw = 0, minFloorCosine = 0.7f;
	bool awake = true;
	bool fly = false, forceDeltaMove = false, useVelocityMove = false, contact = false;
	monsterMoveResult_t moveResult = MM_OK;

	idPhysics_Monster( World *w ) : world( w ) {
		current.atRest = -1;
		current.onGround = false;
	}
	float Height( void ) const { return current.origin * world->up; }
	float UpSpeed( void ) const { return current.velocity * world->up; }

	void CheckGround( monsterPState_t &state ) { state.onGround = !fly && Height() - world->floor <= CONTACT_EPSILON; }
	monsterMoveResult_t SlideMove( idVec3 &start, idVec3 &velocity, const idVec3 &move, trace_t *impact ) {
		impact->fraction = 1.0f;
		start += move;
		const float below = world->floor - start * world->up;
		if ( below <= 0.0f ) {
			return MM_OK;
		}
		start += world->up * below;
		velocity -= world->up * Min( 0.0f, velocity * world->up );
		impact->fraction = 0.5f;
		impact->c.normal = world->up;
		return MM_SLIDING;
	}
	monsterMoveResult_t StepMove( idVec3 &start, idVec3 &velocity, const idVec3 &move ) { trace_t impact; return SlideMove( start, velocity, move, &impact ); }
	void EvaluateContacts( void ) { contact = Height() - world->floor <= CONTACT_EPSILON; }
	void ClearContacts( void ) { contact = false; }
	void ActivateContactEntities( void ) {}
	void Rest( void ) { current.atRest = 0; current.velocity.Zero(); awake = false; }
	void Activate( void ) { current.atRest = -1; awake = true; }
	bool IsOutsideWorld( void ) const { return false; }

	bool Evaluate( int timeStepMSec, int endTimeMSec );

	// what idPush does before the monster thinks: carry a rider, report the speed
	void Push( const idVec3 &velocity, float step ) {
		Activate();
		current.origin += velocity * step;
		current.pushVelocity += velocity;
	}
	void Tick( const idVec3 &pusherVelocity, int ms ) {
		const float step = MS2SEC( ms );
		world->floor += ( pusherVelocity * world->up ) * step;
		if ( contact && pusherVelocity != vec3_origin ) {
			Push( pusherVelocity, step );
		}
		if ( awake ) {
			Evaluate( ms, 0 );
		}
	}
};

template<> bool idPhysics_Monster<true>::Evaluate( int timeStepMSec, int endTimeMSec ) {
	(void)endTimeMSec;
// @WITH_RULE@
}

template<> bool idPhysics_Monster<false>::Evaluate( int timeStepMSec, int endTimeMSec ) {
	(void)endTimeMSec;
// @WITHOUT_RULE@
}

template<bool RULE>
struct Run {
	World world;
	idPhysics_Monster<RULE> monster;
	Run( const idVec3 &up, const idVec3 &side, float height ) : world(), monster( &world ) {
		world.up = up;
		world.side = side;
		monster.gravityNormal = -up;
		monster.gravityVector = -up * 1066.0f;
		monster.current.origin = up * height;
	}
};

static bool SameState( const monsterPState_t &a, const monsterPState_t &b ) {
	return a.onGround == b.onGround && a.origin == b.origin && a.velocity == b.velocity && a.lastPushVelocity == b.lastPushVelocity;
}

static void Landing( const idVec3 &up, const idVec3 &side, float speed, int ms ) {
	Run<true> with( up, side, 100.0f );
	Run<false> without( up, side, 100.0f );
	const idVec3 lift = up * -speed;
	int landed = -1, groundedWith = 0, groundedWithout = 0, landedWithout = -1;
	const int after = 2000 / ms;
	for ( int tick = 0; tick < 6000 / ms; tick++ ) {
		with.monster.Tick( lift, ms );
		without.monster.Tick( lift, ms );
		if ( landed < 0 && with.monster.contact ) {
			landed = tick;
		} else if ( landed >= 0 && tick <= landed + after ) {
			groundedWith += with.monster.current.onGround;
			if ( tick == landed + 1 ) {
				CHECK( with.monster.current.onGround, "speed %g, %d ms: not on the ground one tick after landing", speed, ms );
			}
		}
		if ( landedWithout < 0 && without.monster.contact ) {
			landedWithout = tick;
		} else if ( landedWithout >= 0 && tick <= landedWithout + after ) {
			groundedWithout += without.monster.current.onGround;
		}
	}
	CHECK( landed > 0 && landed == landedWithout, "speed %g: the drop itself must not change", speed );
	CHECK( groundedWith == after, "speed %g, %d ms: on the ground in %d of %d ticks", speed, ms, groundedWith, after );
	if ( ms == 16 ) {	// the campaign's step; at shorter ones the first hop can stay inside the contact distance
		CHECK( groundedWithout == 0, "speed %g: the control should hop for good, was on the ground %d ticks", speed, groundedWithout );
	}
	CHECK( fabsf( with.monster.UpSpeed() + speed ) < 0.1f, "speed %g: the rider moves at %g", speed, with.monster.UpSpeed() );
	CHECK( with.monster.Height() - with.world.floor <= CONTACT_EPSILON, "speed %g: the rider is off the lift", speed );
}

// The rule must not touch a pusher that rises, slides or stands still.
static void Unchanged( const idVec3 &up, const idVec3 &side, const idVec3 &pusher, const char *what ) {
	Run<true> with( up, side, 60.0f );
	Run<false> without( up, side, 60.0f );
	bool same = true;
	for ( int tick = 0; tick < 200; tick++ ) {
		with.monster.Tick( pusher, 16 );
		without.monster.Tick( pusher, 16 );
		same &= SameState( with.monster.current, without.monster.current );
	}
	CHECK( same, "%s pusher: the monster moves differently", what );
	CHECK( with.monster.contact, "%s pusher: the monster never landed", what );
}

template<bool RULE>
static void Ride( Run<RULE> &run, float speed ) {
	run.monster.current.origin = run.world.up * 0.0f;
	run.monster.current.onGround = true;
	run.monster.contact = true;
	run.monster.current.velocity = run.monster.current.lastPushVelocity = run.world.up * -speed;
	for ( int tick = 0; tick < 20; tick++ ) {
		run.monster.Tick( run.world.up * -speed, 16 );
	}
}

static void Riding( const idVec3 &up, const idVec3 &side ) {
	{	// steady, then the lift stops
		Run<true> with( up, side, 0.0f );
		Run<false> without( up, side, 0.0f );
		Ride( with, 38.5f );
		Ride( without, 38.5f );
		CHECK( with.monster.current.onGround && SameState( with.monster.current, without.monster.current ), "a steady ride changed" );
		bool same = true, grounded = true;
		for ( int tick = 0; tick < 60; tick++ ) {
			with.monster.Tick( vec3_origin, 16 );
			without.monster.Tick( vec3_origin, 16 );
			same &= SameState( with.monster.current, without.monster.current );
			grounded &= with.monster.current.onGround;
		}
		CHECK( same && grounded, "a stopping lift: same %d, on the ground %d", same, grounded );
	}
	{	// the lift speeds up: the first tick is the rider's own, then it lands and stays
		Run<true> with( up, side, 0.0f );
		Run<false> without( up, side, 0.0f );
		Ride( with, 38.5f );
		Ride( without, 38.5f );
		with.monster.Tick( up * -77.0f, 16 );
		without.monster.Tick( up * -77.0f, 16 );
		CHECK( SameState( with.monster.current, without.monster.current ), "a rider's reaction to a faster lift changed" );
		int grounded = 0;
		for ( int tick = 0; tick < 80; tick++ ) {
			with.monster.Tick( up * -77.0f, 16 );
			grounded += tick >= 20 && with.monster.current.onGround;
		}
		CHECK( grounded == 60, "after the lift sped up the rider was on the ground in %d of 60 ticks", grounded );
	}
}

// An upward impulse in the same tick as the first push survives.
static void Knockback( const idVec3 &up, const idVec3 &side, float impulse ) {
	const float speed = 38.5f;
	const idVec3 lift = up * -speed;
	Run<true> with( up, side, 60.0f );
	Run<false> without( up, side, 60.0f );
	while ( !with.monster.contact ) {
		with.monster.Tick( lift, 16 );
		without.monster.Tick( lift, 16 );
	}
	const idVec3 kick = up * impulse + side * 90.0f;
	with.monster.current.velocity += kick;
	without.monster.current.velocity += kick;
	with.monster.Tick( lift, 16 );
	without.monster.Tick( lift, 16 );
	const float lost = without.monster.UpSpeed() - with.monster.UpSpeed();
	CHECK( lost >= -0.01f && lost <= speed + 0.01f, "impulse %g: lost %g of its upward speed", impulse, lost );
	CHECK( !with.monster.current.onGround, "impulse %g: the monster was held down", impulse );
	CHECK( fabsf( ( with.monster.current.velocity - without.monster.current.velocity ) * side ) < 0.01f, "impulse %g: sideways speed changed", impulse );
}

// A crusher that comes down on a monster in the air pushes it without a floor.
static void Crusher( const idVec3 &up, const idVec3 &side, float monsterSpeed ) {
	const float speed = 38.5f;
	Run<true> with( up, side, 500.0f );
	Run<false> without( up, side, 500.0f );
	with.monster.current.velocity = without.monster.current.velocity = up * monsterSpeed;
	with.monster.Push( up * -speed, 0.016f );
	without.monster.Push( up * -speed, 0.016f );
	with.monster.Evaluate( 16, 0 );
	without.monster.Evaluate( 16, 0 );
	const float lost = without.monster.UpSpeed() - with.monster.UpSpeed();
	CHECK( !with.monster.current.onGround && !with.monster.contact, "crusher, speed %g: a monster in the air counts as on the ground", monsterSpeed );
	CHECK( lost >= -0.01f && lost <= speed + 0.01f, "crusher, speed %g: lost %g", monsterSpeed, lost );
	if ( monsterSpeed <= -speed ) {
		CHECK( SameState( with.monster.current, without.monster.current ), "crusher, speed %g: a falling monster changed", monsterSpeed );
	}
}

// Flying, scripted deltas and no gravity never take the rule.
static void Exempt( const idVec3 &up, const idVec3 &side ) {
	for ( int kind = 0; kind < 3; kind++ ) {
		Run<true> with( up, side, 0.1f );
		Run<false> without( up, side, 0.1f );
		with.monster.fly = without.monster.fly = kind == 0;
		with.monster.forceDeltaMove = without.monster.forceDeltaMove = kind == 1;
		if ( kind == 2 ) {
			with.monster.gravityNormal = without.monster.gravityNormal = vec3_zero;
			with.monster.gravityVector = without.monster.gravityVector = vec3_zero;
		}
		with.monster.Push( up * -38.5f, 0.016f );
		without.monster.Push( up * -38.5f, 0.016f );
		with.monster.Evaluate( 16, 0 );
		without.monster.Evaluate( 16, 0 );
		CHECK( SameState( with.monster.current, without.monster.current ), "exempt case %d changed", kind );
	}
}

int main( void ) {
	const float d = sqrtf( 0.5f );
	const idVec3 ups[] = { idVec3( 0, 0, 1 ), idVec3( 0, 0, -1 ), idVec3( 1, 0, 0 ), idVec3( d, 0, d ) };
	const idVec3 sides[] = { idVec3( 1, 0, 0 ), idVec3( 1, 0, 0 ), idVec3( 0, 1, 0 ), idVec3( 0, 1, 0 ) };
	for ( int i = 0; i < 4; i++ ) {
		const float speeds[] = { 38.5f, 80.0f, 200.0f };
		for ( float speed : speeds ) {
			Landing( ups[i], sides[i], speed, 16 );
			Landing( ups[i], sides[i], speed, 8 );
		}
		Unchanged( ups[i], sides[i], ups[i] * 38.5f, "a rising" );
		Unchanged( ups[i], sides[i], sides[i] * 120.0f, "a sideways" );
		Unchanged( ups[i], sides[i], vec3_origin, "a still" );
		Riding( ups[i], sides[i] );
		Knockback( ups[i], sides[i], 120.0f );
		Knockback( ups[i], sides[i], 400.0f );
		Crusher( ups[i], sides[i], 200.0f );
		Crusher( ups[i], sides[i], 0.0f );
		Crusher( ups[i], sides[i], -300.0f );
		Exempt( ups[i], sides[i] );
	}
	printf( "monster_pusher_landing: %d checks, %d failures\n", checks, failures );
	return failures ? 1 : 0;
}
