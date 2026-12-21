// GRINCH Minecraft API implementation (JNI, 1.21.11 intermediary names).
// Everything here runs on the game's render thread (our wglSwapBuffers hook context).
#include "core/interop/mcapi.h"
#include "core/client.h"
#include "core/friends.h"
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace grinch::mc {
namespace M = ::mc; // generated name tables
using grinch::friends;

// ---------------------------------------------------------------- caches
#define JC(a) static jclass C_##a = nullptr
JC(Mc); JC(Lp); JC(Acp); JC(Cl); JC(Ent); JC(Liv); JC(Pl); JC(Opt); JC(Key); JC(Oi); JC(Gm); JC(Inv);
JC(Is); JC(Itm); JC(Blk); JC(Bsb); JC(Block); JC(Gr); JC(Cam); JC(Ms); JC(Trm); JC(Atr); JC(Amap); JC(Ainst);
JC(Cc); JC(Gm2); JC(Gui); JC(Scr); JC(Acs); JC(Acm); JC(Slot); JC(Sb); JC(Pt); JC(Tm); JC(Tmv); JC(Hr); JC(Hrt);
JC(Ehr); JC(Bhr); JC(V3); JC(V2); JC(Ab); JC(Bp); JC(Vi); JC(Ck); JC(Ih); JC(Dir); JC(Cmp); JC(Cf); JC(Mh);
JC(Win); JC(Dt); JC(Dtt); JC(Plst); JC(Scl); JC(Conn); JC(Ie); JC(Fd); JC(Reg); JC(Rgy); JC(Rl); JC(Lvl);
JC(Bg); JC(Ccs); JC(Ccs2); JC(Cka); JC(Lcs); JC(Pc); JC(Pcd); JC(Sbs); JC(Pal); JC(Et); JC(Cpc); JC(Cv); JC(Cpx); JC(Lha);
JC(Cpl); JC(Props); JC(Pi); JC(Gt);
JC(Mfx); JC(Mei); JC(Lac); JC(Dif); JC(Eqs); JC(Ien); JC(Hol); // explosion damage inputs
JC(Dcg); JC(Dcs); // spear piercing attack
JC(Rp); JC(Inp); JC(Ct); // freecam
JC(Ds); // damage events

// JDK/library classes. FindClass returns a LOCAL ref: it dies when the JNI
// frame that ran init returns, so runtime users (setGamma's Double, the netty
// config lookup) would dereference a stale ref frames later. Promote to global.
static jclass C_Iterable = nullptr, C_Iterator = nullptr, C_GameProfile = nullptr, C_NettyChannel = nullptr, C_List = nullptr;
static jclass C_Double = nullptr, C_Gpr = nullptr, C_NettyConfig = nullptr;
static jclass C_Integer = nullptr; // boxed Integer -> intValue for state property reads
static jclass C_UUID = nullptr;    // UUID.version() for anti-bot
static jmethodID CT_Double = nullptr, M_Integer_intValue = nullptr, M_UUID_version = nullptr;

#define DECL_F(a, n) static jfieldID F_##a##_##n = nullptr
#define DECL_M(a, n) static jmethodID M_##a##_##n = nullptr

DECL_F(Mc, player); DECL_F(Mc, level); DECL_F(Mc, options); DECL_F(Mc, gameMode); DECL_F(Mc, screen);
DECL_F(Mc, hitResult); DECL_F(Mc, crosshairPickEntity); DECL_F(Mc, window); DECL_F(Mc, gui); DECL_F(Mc, singleplayerServer);
DECL_F(Mc, gameRenderer); DECL_F(Mc, rightClickDelay); DECL_F(Mc, cameraEntity); DECL_F(Mc, mouseHandler); DECL_F(Mc, deltaTracker);
DECL_F(Ent, xRot); DECL_F(Ent, yRot); DECL_F(Ent, xRotO); DECL_F(Ent, yRotO); DECL_F(Ent, xo); DECL_F(Ent, yo); DECL_F(Ent, zo);
DECL_F(Ent, xOld); DECL_F(Ent, yOld); DECL_F(Ent, zOld); DECL_F(Ent, onGround); DECL_F(Ent, tickCount); DECL_F(Ent, deltaMovement);
DECL_F(Ent, uuid); DECL_F(Ent, type); DECL_F(Ent, position); DECL_F(Ent, fallDistance); DECL_F(Ent, id); DECL_F(Ent, level);
DECL_F(Liv, hurtTime); DECL_F(Liv, absorptionAmount); DECL_F(Liv, noJumpDelay);
DECL_F(Pl, inventoryMenu);
DECL_F(Lp, connection);
DECL_F(Mc, missTime); DECL_F(Lp, input); DECL_F(Pl, inventory); DECL_F(Pl, foodData); DECL_F(Liv, attributes); DECL_F(Liv, equipment);
DECL_F(Liv, xxa); DECL_F(Liv, zza); DECL_F(Liv, jumping);
DECL_M(Mc, setCameraEntity); DECL_M(Lp, sendPosition); DECL_M(Ent, setPos);
DECL_M(Liv, setHealth); DECL_M(Liv, getAbsorptionAmount); DECL_M(Liv, setAbsorptionAmount);
DECL_F(Liv, lastDamageStamp); DECL_M(Liv, getLastDamageSource);
DECL_M(Ds, getEntity); DECL_M(Ds, getDirectEntity); DECL_M(Ds, getSourcePosition); DECL_M(Ds, typeHolder);
DECL_F(Opt, keyAttack); DECL_F(Opt, keyUse); DECL_F(Opt, keyJump); DECL_F(Opt, keyShift); DECL_F(Opt, keySprint);
DECL_F(Opt, keyInventory); DECL_F(Opt, keyChat); DECL_F(Opt, keyUp); DECL_F(Opt, keyLeft); DECL_F(Opt, keyDown); DECL_F(Opt, keyRight);
DECL_F(Opt, gamma); DECL_F(Opt, chatVisibility); DECL_F(Opt, hideGui); DECL_F(Opt, pauseOnLostFocus);
DECL_F(Opt, graphicsPreset);
DECL_M(Opt, getCameraType); DECL_M(Opt, setCameraType);
DECL_F(Oi, value);
DECL_F(Gm, destroyDelay); DECL_F(Gm, destroyProgress); DECL_F(Gm, destroyTicks); DECL_F(Gm, isDestroying); DECL_F(Gm, destroyBlockPos);
DECL_F(Inv, selected);
DECL_F(Cl, players); DECL_F(Cl, rainLevel); DECL_F(Cl, thunderLevel);
DECL_F(Gr, mainCamera);
DECL_F(Cam, position); DECL_F(Cam, xRot); DECL_F(Cam, yRot); DECL_F(Cam, initialized);
#ifdef GRINCH_FABRIC_STARTUP
DECL_F(Cam, detached);
DECL_M(Cam, setPosition); DECL_M(Cam, setRotation);
#endif
DECL_F(Ms, tickRateManager); DECL_F(Ms, playerList); DECL_F(Ms, connection);
DECL_F(Cc, allMessages);
DECL_F(Gm2, addedTime); DECL_F(Gm2, content);
DECL_F(Acs, menu);
DECL_F(Acm, slots); DECL_F(Acm, containerId);
DECL_F(Slot, index);
DECL_F(Pt, color);
DECL_F(Scl, connections);
DECL_F(Conn, channel);
DECL_F(Ccs, storage); DECL_F(Ccs2, chunks); DECL_F(Cka, sections); DECL_F(Cka, chunkPos);
DECL_F(Lcs, states);
DECL_F(Pc, data); DECL_F(Pcd, storage); DECL_F(Pcd, palette);
DECL_F(Sbs, data); DECL_F(Sbs, bits); DECL_F(Sbs, mask); DECL_F(Sbs, size); DECL_F(Sbs, valuesPerLong);
DECL_F(Cpx, x); DECL_F(Cpx, z);
DECL_F(V3, x); DECL_F(V3, y); DECL_F(V3, z);
DECL_F(V2, x); DECL_F(V2, y);
DECL_F(Ab, minX); DECL_F(Ab, minY); DECL_F(Ab, minZ); DECL_F(Ab, maxX); DECL_F(Ab, maxY); DECL_F(Ab, maxZ);

DECL_M(Mc, getInstance); DECL_M(Mc, startAttack); DECL_M(Mc, startUseItem); DECL_M(Mc, getSingleplayerServer);
DECL_M(Mc, getFps); DECL_M(Mc, setScreen); DECL_M(Mc, hasSingleplayerServer); DECL_M(Mc, getCameraEntity);
DECL_M(Mc, getDeltaTracker);
DECL_M(Ent, setDeltaMovement); DECL_M(Ent, isAlive); DECL_M(Ent, makeBoundingBox); DECL_M(Ent, getEyeHeight);
DECL_M(Ent, distanceToSqr); DECL_M(Ent, isSpectator); DECL_M(Ent, isInvisible);
DECL_M(Ent, isSprinting); DECL_M(Ent, setSprinting); DECL_M(Ent, getEyePosition); DECL_M(Ent, isInWater); DECL_M(Ent, isPassenger);
DECL_M(Ent, setRot); DECL_M(Ent, getYRot); DECL_M(Ent, getXRot); DECL_M(Ent, isShiftKeyDown); DECL_M(Ent, isOnFire);
DECL_M(Liv, getHealth); DECL_M(Liv, getMaxHealth); DECL_M(Liv, getMainHandItem); DECL_M(Liv, getOffhandItem); DECL_M(Liv, getArmorValue);
DECL_M(Liv, isDeadOrDying); DECL_M(Liv, getAttributes); DECL_M(Liv, swing); DECL_M(Liv, isUsingItem); DECL_M(Liv, isBlocking);
DECL_M(Pl, getInventory); DECL_M(Pl, getFoodData); DECL_M(Pl, getAbilities); DECL_M(Pl, drop); DECL_M(Pl, getGameProfile); DECL_M(Pl, closeContainer);
DECL_M(Key, isDown); DECL_M(Key, setDown); DECL_M(Key, consumeClick);
DECL_M(Oi, set); DECL_M(Oi, get);
DECL_M(Gm, attack); DECL_M(Gm, useItem); DECL_M(Gm, handleInventoryMouseClick); DECL_M(Gm, useItemOn); DECL_M(Gm, destroyBlock);
DECL_M(Gm, startDestroyBlock); DECL_M(Gm, continueDestroyBlock); DECL_M(Gm, stopDestroyBlock); DECL_M(Gm, sameDestroyTarget);
DECL_M(Gm, releaseUsingItem); DECL_M(Gm, ensureHasSentCarriedItem); DECL_M(Gm, getPlayerMode);
DECL_M(Inv, getSelectedSlot); DECL_M(Inv, setSelectedSlot); DECL_M(Inv, getSelectedItem); DECL_M(Inv, getNonEquipmentItems);
DECL_M(Is, getItem); DECL_M(Is, getCount); DECL_M(Is, isEmpty); DECL_M(Is, getHoverName); DECL_M(Is, getDamageValue); DECL_M(Is, isEnchanted);
DECL_M(Bsb, isAir); DECL_M(Bsb, getBlock); DECL_M(Bsb, getProp); DECL_M(Block, defaultBlockState);
DECL_M(Gr, getFov); DECL_M(Gr, pick);
DECL_M(Cam, xRot); DECL_M(Cam, yRot);
DECL_M(Ms, getPlayerList); DECL_M(Ms, getConnection);
DECL_M(Trm, setTickRate); DECL_M(Trm, tickrate);
DECL_M(Amap, getInstance); DECL_M(Ainst, setBaseValue); DECL_M(Ainst, getBaseValue); DECL_M(Ainst, getValue);
DECL_M(Cc, clearMessages);
DECL_M(Gui, getChat);
DECL_M(Scr, onClose);
DECL_M(Acm, getSlot);
DECL_M(Slot, hasItem); DECL_M(Slot, getItem);
DECL_M(Sb, addPlayerTeam); DECL_M(Sb, addPlayerToTeam); DECL_M(Sb, getPlayerTeam); DECL_M(Sb, getPlayersTeam); DECL_M(Sb, removePlayerFromTeam);
DECL_F(Pt, players); DECL_M(Tm, getNameTagVisibility);
DECL_M(Pt, setNameTagVisibility); DECL_M(Pt, setSeeFriendlyInvisibles);
DECL_M(Tm, getColor);
DECL_M(Ehr, getEntity);
DECL_M(Cmp, getString);
DECL_M(Cf, getColor);
DECL_M(Mh, releaseMouse); DECL_M(Mh, grabMouse);
DECL_M(Win, getScreenWidth); DECL_M(Win, getScreenHeight);
DECL_M(Dt, getGameTimeDeltaTicks); DECL_M(Dt, getGameTimeDeltaPartialTick);
DECL_M(Plst, getPlayer);
DECL_M(Scl, getConnections);
DECL_M(Ie, getItem);
DECL_M(Fd, getFoodLevel);
DECL_M(Rgy, getKey);
DECL_M(Rl, toShortString);
DECL_M(Lvl, getScoreboard);
DECL_M(Bg, getBlockState);
DECL_M(Pal, valueFor); DECL_M(Pal, getSize);
DECL_M(Et, toShortString);
DECL_M(Lha, getMinY);
DECL_M(Vi, getX); DECL_M(Vi, getY); DECL_M(Vi, getZ);
DECL_M(Cl, entitiesForRendering);
DECL_M(Cpl, sendChat); DECL_M(Cpl, sendCommand); DECL_M(Cpl, getPlayerInfo);
DECL_M(Pi, getLatency); DECL_M(Pi, getGameMode); DECL_M(Gt, getId);
DECL_M(Liv, getEffect); DECL_M(Liv, getItemBySlot); DECL_M(Is, getEnchantments); DECL_M(Mei, getAmplifier);
DECL_M(Lac, getDifficulty); DECL_M(Dif, getId); DECL_M(Ien, entrySet); DECL_M(Hol, getRegisteredName);
DECL_M(Pl, getAttackStrengthScale);
static jmethodID M_Gm_piercingAttack = nullptr, M_Dcg_get = nullptr; // optional (spear)
static jfieldID SF_Dcs_piercing = nullptr;
static jfieldID SF_Atr_toughness = nullptr, SF_Mfx_resistance = nullptr, SF_Eqs_slot[4] = {};
static jfieldID SF_Mfx_strength = nullptr, SF_Mfx_weakness = nullptr;
static jclass C_O2IEntry = nullptr; // fastutil Object2IntMap.Entry (enchantment level pairs)
static jmethodID M_O2IEntry_getKey = nullptr, M_O2IEntry_getIntValue = nullptr;

static jfieldID SF_Atr_entityRange = nullptr, SF_Atr_blockRange = nullptr, SF_Atr_attackSpeed = nullptr;
static jfieldID SF_Reg_ITEM = nullptr, SF_Reg_ENTITY_TYPE = nullptr, SF_Reg_BLOCK = nullptr;
static jfieldID SF_Cv_HIDDEN = nullptr, SF_Cv_FULL = nullptr, SF_Cv_SYSTEM = nullptr;
static jfieldID SF_Tmv_NEVER = nullptr, SF_Tmv_ALWAYS = nullptr;
static jfieldID SF_Gpr_FAST = nullptr, SF_Gpr_FANCY = nullptr;
static jfieldID SF_Ck_QUICK_MOVE = nullptr, SF_Ck_SWAP = nullptr, SF_Ck_PICKUP = nullptr, SF_Ck_THROW = nullptr;
static jfieldID SF_Ih_MAIN = nullptr, SF_Ih_OFF = nullptr;
static jfieldID SF_Props_CHARGES = nullptr;
static jfieldID SF_Ct_FIRST_PERSON = nullptr;
#ifdef GRINCH_FABRIC_STARTUP
static jfieldID SF_Ct_THIRD_PERSON_BACK = nullptr;
#endif
static jmethodID M_Iterable_iterator = nullptr, M_Iterator_hasNext = nullptr, M_Iterator_next = nullptr;
static jmethodID M_GameProfile_getName = nullptr, M_Netty_setAutoRead = nullptr;
static jmethodID M_Netty_channel_config = nullptr;
static jmethodID M_List_get = nullptr, M_List_size = nullptr;
static jmethodID CT_Bp = nullptr, CT_Bhr = nullptr, CT_Ehr = nullptr, CT_V3 = nullptr;
static jmethodID CT_Rp = nullptr, CT_Inp = nullptr, SM_Bhr_miss = nullptr;

static jobject G_mc = nullptr;
static bool inited = false;

// ---------------------------------------------------------------- lookup helpers
static jclass load(const char* name) { return jvm::classGlobal(name); }
static jfieldID fld(jclass c, const char* n, const char* sig) {
  jfieldID f = jvm::env->GetFieldID(c, n, sig);
  if (!f && jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  return f;
}
static jfieldID sfld(jclass c, const char* n, const char* sig) {
  jfieldID f = jvm::env->GetStaticFieldID(c, n, sig);
  if (!f && jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  return f;
}
static jmethodID mth(jclass c, const char* n, const char* sig) {
  jmethodID m = jvm::env->GetMethodID(c, n, sig);
  if (m) return m;
  if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  // GetMethodID resolves instance methods; static ones (Minecraft.getInstance,
  // Attributes.getInstance) need the static variant. Try it before giving up.
  m = jvm::env->GetStaticMethodID(c, n, sig);
  if (!m && jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  return m;
}
static jmethodID smth(jclass c, const char* n, const char* sig) {
  jmethodID m = jvm::env->GetStaticMethodID(c, n, sig);
  if (!m && jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  return m;
}
static void clearEx() { if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear(); }
// FindClass -> owning global ref (the local dies with the init frame).
static jclass gref(const char* name) {
  jclass l = jvm::env->FindClass(name);
  if (!l || jvm::env->ExceptionCheck()) {
    if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
    return nullptr;
  }
  jclass g = (jclass)jvm::env->NewGlobalRef(l);
  jvm::env->DeleteLocalRef(l);
  return g;
}

// ---------------------------------------------------------------- init
bool init() {
  if (inited) return true;
  if (!jvm::init()) { dlogf("jvm init failed"); return false; }
  JNIEnv* e = jvm::env;

  struct Need { jclass* out; const char* named; };
  Need needs[] = {
    {&C_Mc, M::Mc::kClass}, {&C_Lp, M::Lp::kClass}, {&C_Acp, M::Acp::kClass}, {&C_Cl, M::Cl::kClass},
    {&C_Ent, M::Ent::kClass}, {&C_Liv, M::Liv::kClass}, {&C_Pl, M::Pl::kClass}, {&C_Opt, M::Opt::kClass},
    {&C_Key, M::Key::kClass}, {&C_Oi, M::Oi::kClass}, {&C_Gm, M::Gm::kClass}, {&C_Inv, M::Inv::kClass},
    {&C_Is, M::Is::kClass}, {&C_Itm, M::Itm::kClass}, {&C_Blk, M::Blk::kClass}, {&C_Bsb, M::Bsb::kClass},
    {&C_Block, M::Block::kClass}, {&C_Gr, M::Gr::kClass}, {&C_Cam, M::Cam::kClass}, {&C_Ms, M::Ms::kClass},
    {&C_Ct, M::Ct::kClass},
    {&C_Trm, M::Trm::kClass}, {&C_Atr, M::Atr::kClass}, {&C_Amap, M::Amap::kClass}, {&C_Ainst, M::Ainst::kClass},
    {&C_Cc, M::Cc::kClass}, {&C_Gm2, M::Gm2::kClass}, {&C_Gui, M::Gui::kClass}, {&C_Scr, M::Scr::kClass},
    {&C_Acs, M::Acs::kClass}, {&C_Acm, M::Acm::kClass}, {&C_Slot, M::Slot::kClass}, {&C_Sb, M::Sb::kClass},
    {&C_Pt, M::Pt::kClass}, {&C_Tm, M::Tm::kClass}, {&C_Tmv, M::Tmv::kClass}, {&C_Hr, M::Hr::kClass},
    {&C_Hrt, M::Hrt::kClass}, {&C_Ehr, M::Ehr::kClass}, {&C_Bhr, M::Bhr::kClass}, {&C_V3, M::V3::kClass},
    {&C_V2, M::V2::kClass}, {&C_Ab, M::Ab::kClass}, {&C_Bp, M::Bp::kClass}, {&C_Vi, M::Vi::kClass},
    {&C_Ck, M::Ck::kClass}, {&C_Ih, M::Ih::kClass}, {&C_Dir, M::Dir::kClass}, {&C_Cmp, M::Cmp::kClass},
    {&C_Cf, M::Cf::kClass}, {&C_Mh, M::Mh::kClass}, {&C_Win, M::Win::kClass}, {&C_Dt, M::Dt::kClass},
    {&C_Dtt, M::Dtt::kClass}, {&C_Plst, M::Plst::kClass}, {&C_Scl, M::Scl::kClass}, {&C_Conn, M::Conn::kClass},
    {&C_Ie, M::Ie::kClass}, {&C_Fd, M::Fd::kClass}, {&C_Reg, M::Reg::kClass}, {&C_Rgy, M::Rgy::kClass},
    {&C_Rl, M::Rl::kClass}, {&C_Lvl, M::Lvl::kClass}, {&C_Bg, M::Bg::kClass}, {&C_Ccs, M::Ccs::kClass},
    {&C_Ccs2, M::Ccs2::kClass}, {&C_Cka, M::Cka::kClass}, {&C_Lcs, M::Lcs::kClass}, {&C_Pc, M::Pc::kClass},
    {&C_Pcd, M::Pcd::kClass}, {&C_Sbs, M::Sbs::kClass}, {&C_Pal, M::Pal::kClass}, {&C_Et, M::Et::kClass},
    {&C_Cpc, M::Cpc::kClass}, {&C_Cv, M::Cv::kClass}, {&C_Cpx, M::Cpx::kClass}, {&C_Lha, M::Lha::kClass},
    {&C_Cpl, M::Cpl::kClass}, {&C_Gpr, M::Gpr::kClass}, {&C_Props, M::Props::kClass},
    {&C_Pi, M::Pi::kClass}, {&C_Gt, M::Gt::kClass},
    {&C_Mfx, M::Mfx::kClass}, {&C_Mei, M::Mei::kClass}, {&C_Lac, M::Lac::kClass}, {&C_Dif, M::Dif::kClass},
    {&C_Eqs, M::Eqs::kClass}, {&C_Ien, M::Ien::kClass}, {&C_Hol, M::Hol::kClass},
    {&C_Dcg, M::Dcg::kClass}, {&C_Dcs, M::Dcs::kClass},
    {&C_Rp, M::Rp::kClass}, {&C_Inp, M::Inp::kClass}, {&C_Ds, M::Ds::kClass},
  };
  for (auto& n : needs) {
    *n.out = load(n.named);
    if (!*n.out) { dlogf("class load failed: %s", n.named); return false; }
  }

  C_Iterable = gref("java/lang/Iterable");
  C_Iterator = gref("java/util/Iterator");
  C_List = gref("java/util/List");
  C_GameProfile = gref("com/mojang/authlib/GameProfile");
  C_NettyChannel = gref("io/netty/channel/Channel");
  // 1.21.11's authlib 7 GameProfile is a record (name(), not getName()) and
  // netty 4.2 moved setAutoRead off Channel onto ChannelConfig.
  C_NettyConfig = gref("io/netty/channel/ChannelConfig");
  C_Double = gref("java/lang/Double");
  CT_Double = C_Double ? mth(C_Double, "<init>", "(D)V") : nullptr;
  C_Integer = gref("java/lang/Integer");
  M_Integer_intValue = C_Integer ? mth(C_Integer, "intValue", "()I") : nullptr;
  C_UUID = gref("java/util/UUID");
  M_UUID_version = C_UUID ? mth(C_UUID, "version", "()I") : nullptr; // optional: anti-bot UUID check
  M_Iterable_iterator = mth(C_Iterable, "iterator", "()Ljava/util/Iterator;");
  M_Iterator_hasNext = mth(C_Iterator, "hasNext", "()Z");
  M_Iterator_next = mth(C_Iterator, "next", "()Ljava/lang/Object;");
  M_List_get = mth(C_List, "get", "(I)Ljava/lang/Object;");
  M_List_size = mth(C_List, "size", "()I");
  M_GameProfile_getName = mth(C_GameProfile, "name", "()Ljava/lang/String;");
  M_Netty_channel_config = mth(C_NettyChannel, "config", "()Lio/netty/channel/ChannelConfig;");
  M_Netty_setAutoRead = mth(C_NettyConfig, "setAutoRead", "(Z)Lio/netty/channel/ChannelConfig;");
  if (!C_Iterable || !C_Iterator || !C_List || !C_GameProfile || !C_NettyChannel ||
      !M_Iterable_iterator || !M_Iterator_hasNext || !M_Iterator_next || !M_List_get || !M_List_size ||
      !M_GameProfile_getName || !M_Netty_setAutoRead || !M_Netty_channel_config) {
    dlogf("jdk method lookup failed: Iterable=%d Iterator=%d List=%d GameProfile=%d "
          "NettyChannel=%d it=%d hn=%d nx=%d get=%d size=%d name=%d autoRead=%d",
          C_Iterable ? 1 : 0, C_Iterator ? 1 : 0, C_List ? 1 : 0, C_GameProfile ? 1 : 0,
          C_NettyChannel ? 1 : 0, M_Iterable_iterator ? 1 : 0, M_Iterator_hasNext ? 1 : 0,
          M_Iterator_next ? 1 : 0, M_List_get ? 1 : 0, M_List_size ? 1 : 0,
          M_GameProfile_getName ? 1 : 0, M_Netty_setAutoRead ? 1 : 0);
    return false;
  }

// Every bind is recorded so a silent null (drifted intermediary name, wrong
// descriptor) fails init by name instead of crashing on first use later.
  static std::vector<std::pair<const char*, void*>> binds;
#define BIND_F(a, n) do { F_##a##_##n = fld(C_##a, M::a::f_##n, M::a::fd_##n); \
                          binds.push_back({ #a "::" #n, (void*)(uintptr_t)F_##a##_##n }); } while (0)
#define BIND_M(a, n) do { M_##a##_##n = mth(C_##a, M::a::m_##n, M::a::md_##n); \
                          binds.push_back({ #a "::" #n, (void*)(uintptr_t)M_##a##_##n }); } while (0)
  BIND_F(Mc, player); BIND_F(Mc, level); BIND_F(Mc, options); BIND_F(Mc, gameMode); BIND_F(Mc, screen);
  BIND_F(Mc, hitResult); BIND_F(Mc, crosshairPickEntity); BIND_F(Mc, window); BIND_F(Mc, gui); BIND_F(Mc, singleplayerServer);
  BIND_F(Mc, gameRenderer); BIND_F(Mc, rightClickDelay); BIND_F(Mc, cameraEntity); BIND_F(Mc, mouseHandler); BIND_F(Mc, deltaTracker);
  BIND_F(Ent, xRot); BIND_F(Ent, yRot); BIND_F(Ent, xRotO); BIND_F(Ent, yRotO); BIND_F(Ent, xo); BIND_F(Ent, yo); BIND_F(Ent, zo);
  BIND_F(Ent, xOld); BIND_F(Ent, yOld); BIND_F(Ent, zOld); BIND_F(Ent, onGround); BIND_F(Ent, tickCount); BIND_F(Ent, deltaMovement);
  BIND_F(Ent, uuid); BIND_F(Ent, type); BIND_F(Ent, position); BIND_F(Ent, fallDistance); BIND_F(Ent, id); BIND_F(Ent, level);
  BIND_F(Liv, hurtTime); BIND_F(Liv, absorptionAmount); BIND_F(Liv, noJumpDelay);
  BIND_F(Pl, inventoryMenu);
  BIND_F(Lp, connection);
  BIND_F(Mc, missTime); BIND_F(Lp, input); BIND_F(Pl, inventory); BIND_F(Pl, foodData); BIND_F(Liv, attributes); BIND_F(Liv, equipment);
  BIND_F(Liv, xxa); BIND_F(Liv, zza); BIND_F(Liv, jumping);
  BIND_M(Mc, setCameraEntity); BIND_M(Lp, sendPosition); BIND_M(Ent, setPos);
  BIND_M(Liv, setHealth); BIND_M(Liv, getAbsorptionAmount); BIND_M(Liv, setAbsorptionAmount);
  BIND_F(Liv, lastDamageStamp); BIND_M(Liv, getLastDamageSource);
  BIND_M(Ds, getEntity); BIND_M(Ds, getDirectEntity); BIND_M(Ds, getSourcePosition); BIND_M(Ds, typeHolder);
  BIND_F(Opt, keyAttack); BIND_F(Opt, keyUse); BIND_F(Opt, keyJump); BIND_F(Opt, keyShift); BIND_F(Opt, keySprint);
  BIND_F(Opt, keyInventory); BIND_F(Opt, keyChat); BIND_F(Opt, keyUp); BIND_F(Opt, keyLeft); BIND_F(Opt, keyDown); BIND_F(Opt, keyRight);
  BIND_F(Opt, gamma); BIND_F(Opt, chatVisibility); BIND_F(Opt, hideGui); BIND_F(Opt, pauseOnLostFocus);
  BIND_F(Opt, graphicsPreset);
  BIND_M(Opt, getCameraType); BIND_M(Opt, setCameraType);
  BIND_F(Oi, value);
  BIND_F(Gm, destroyDelay); BIND_F(Gm, destroyProgress); BIND_F(Gm, destroyTicks); BIND_F(Gm, isDestroying); BIND_F(Gm, destroyBlockPos);
  BIND_F(Inv, selected);
  BIND_F(Cl, players); BIND_F(Cl, rainLevel); BIND_F(Cl, thunderLevel);
  BIND_F(Gr, mainCamera);
  BIND_F(Cam, position); BIND_F(Cam, xRot); BIND_F(Cam, yRot); BIND_F(Cam, initialized);
#ifdef GRINCH_FABRIC_STARTUP
  BIND_F(Cam, detached);
  BIND_M(Cam, setPosition); BIND_M(Cam, setRotation);
  SF_Ct_THIRD_PERSON_BACK = sfld(C_Ct, M::Ct::sf_THIRD_PERSON_BACK, M::Ct::sfd_THIRD_PERSON_BACK);
  if (!SF_Ct_THIRD_PERSON_BACK) return false;
#endif
  SF_Ct_FIRST_PERSON = sfld(C_Ct, M::Ct::sf_FIRST_PERSON, M::Ct::sfd_FIRST_PERSON);
  if (!SF_Ct_FIRST_PERSON) return false;
  BIND_F(Ms, tickRateManager); BIND_F(Ms, playerList); BIND_F(Ms, connection);
  BIND_F(Cc, allMessages);
  BIND_F(Gm2, addedTime); BIND_F(Gm2, content);
  BIND_F(Acs, menu);
  BIND_F(Acm, slots); BIND_F(Acm, containerId);
  BIND_F(Slot, index);
  BIND_F(Pt, color);
  BIND_F(Scl, connections);
  BIND_F(Conn, channel);
  BIND_F(Ccs, storage); BIND_F(Ccs2, chunks); BIND_F(Cka, sections); BIND_F(Cka, chunkPos);
  BIND_F(Lcs, states);
  BIND_F(Pc, data); BIND_F(Pcd, storage); BIND_F(Pcd, palette);
  BIND_F(Sbs, data); BIND_F(Sbs, bits); BIND_F(Sbs, mask); BIND_F(Sbs, size); BIND_F(Sbs, valuesPerLong);
  BIND_F(Cpx, x); BIND_F(Cpx, z);
  BIND_F(V3, x); BIND_F(V3, y); BIND_F(V3, z);
  BIND_F(V2, x); BIND_F(V2, y);
  BIND_F(Ab, minX); BIND_F(Ab, minY); BIND_F(Ab, minZ); BIND_F(Ab, maxX); BIND_F(Ab, maxY); BIND_F(Ab, maxZ);

  BIND_M(Mc, getInstance); BIND_M(Mc, startAttack); BIND_M(Mc, startUseItem); BIND_M(Mc, getSingleplayerServer);
  BIND_M(Mc, getFps); BIND_M(Mc, setScreen); BIND_M(Mc, hasSingleplayerServer); BIND_M(Mc, getCameraEntity);
  BIND_M(Mc, getDeltaTracker);
  BIND_M(Ent, setDeltaMovement); BIND_M(Ent, isAlive); BIND_M(Ent, makeBoundingBox); BIND_M(Ent, getEyeHeight);
  BIND_M(Ent, distanceToSqr); BIND_M(Ent, isSpectator); BIND_M(Ent, isInvisible);
  BIND_M(Ent, isSprinting); BIND_M(Ent, setSprinting); BIND_M(Ent, getEyePosition); BIND_M(Ent, isInWater); BIND_M(Ent, isPassenger);
  BIND_M(Ent, setRot); BIND_M(Ent, getYRot); BIND_M(Ent, getXRot); BIND_M(Ent, isShiftKeyDown); BIND_M(Ent, isOnFire);
  BIND_M(Liv, getHealth); BIND_M(Liv, getMaxHealth); BIND_M(Liv, getMainHandItem); BIND_M(Liv, getOffhandItem); BIND_M(Liv, getArmorValue);
  BIND_M(Liv, isDeadOrDying); BIND_M(Liv, getAttributes); BIND_M(Liv, swing); BIND_M(Liv, isUsingItem); BIND_M(Liv, isBlocking);
  BIND_M(Pl, getInventory); BIND_M(Pl, getFoodData); BIND_M(Pl, getAbilities); BIND_M(Pl, drop); BIND_M(Pl, getGameProfile); BIND_M(Pl, closeContainer);
  BIND_M(Key, isDown); BIND_M(Key, setDown); BIND_M(Key, consumeClick);
  BIND_M(Oi, set); BIND_M(Oi, get);
  BIND_M(Gm, attack); BIND_M(Gm, useItem); BIND_M(Gm, handleInventoryMouseClick); BIND_M(Gm, useItemOn); BIND_M(Gm, destroyBlock);
  BIND_M(Gm, startDestroyBlock); BIND_M(Gm, continueDestroyBlock); BIND_M(Gm, stopDestroyBlock); BIND_M(Gm, sameDestroyTarget);
  BIND_M(Gm, releaseUsingItem); BIND_M(Gm, ensureHasSentCarriedItem); BIND_M(Gm, getPlayerMode);
  BIND_M(Inv, getSelectedSlot); BIND_M(Inv, setSelectedSlot); BIND_M(Inv, getSelectedItem); BIND_M(Inv, getNonEquipmentItems);
  BIND_M(Is, getItem); BIND_M(Is, getCount); BIND_M(Is, isEmpty); BIND_M(Is, getHoverName); BIND_M(Is, getDamageValue); BIND_M(Is, isEnchanted);
  BIND_M(Bsb, isAir); BIND_M(Bsb, getBlock); BIND_M(Bsb, getProp); BIND_M(Block, defaultBlockState);
  BIND_M(Gr, getFov); BIND_M(Gr, pick);
  BIND_M(Cam, xRot); BIND_M(Cam, yRot);
  BIND_M(Ms, getPlayerList); BIND_M(Ms, getConnection);
  BIND_M(Trm, setTickRate); BIND_M(Trm, tickrate);
  BIND_M(Amap, getInstance); BIND_M(Ainst, setBaseValue); BIND_M(Ainst, getBaseValue); BIND_M(Ainst, getValue);
  BIND_M(Cc, clearMessages);
  BIND_M(Gui, getChat);
  BIND_M(Scr, onClose);
  BIND_M(Acm, getSlot);
  BIND_M(Slot, hasItem); BIND_M(Slot, getItem);
  BIND_M(Sb, addPlayerTeam); BIND_M(Sb, addPlayerToTeam); BIND_M(Sb, getPlayerTeam); BIND_M(Sb, getPlayersTeam); BIND_M(Sb, removePlayerFromTeam);
  BIND_F(Pt, players); BIND_M(Tm, getNameTagVisibility);
  BIND_M(Pt, setNameTagVisibility); BIND_M(Pt, setSeeFriendlyInvisibles);
  BIND_M(Tm, getColor);
  BIND_M(Ehr, getEntity);
  BIND_M(Cmp, getString);
  BIND_M(Cf, getColor);
  BIND_M(Mh, releaseMouse); BIND_M(Mh, grabMouse);
  BIND_M(Win, getScreenWidth); BIND_M(Win, getScreenHeight);
  BIND_M(Dt, getGameTimeDeltaTicks); BIND_M(Dt, getGameTimeDeltaPartialTick);
  BIND_M(Plst, getPlayer);
  BIND_M(Scl, getConnections);
  BIND_M(Ie, getItem);
  BIND_M(Fd, getFoodLevel);
  BIND_M(Rgy, getKey);
  BIND_M(Rl, toShortString);
  BIND_M(Lvl, getScoreboard);
  BIND_M(Bg, getBlockState);
  BIND_M(Pal, valueFor); BIND_M(Pal, getSize);
  BIND_M(Et, toShortString);
  BIND_M(Lha, getMinY);
  BIND_M(Vi, getX); BIND_M(Vi, getY); BIND_M(Vi, getZ);
  BIND_M(Cl, entitiesForRendering);
  BIND_M(Cpl, sendChat); BIND_M(Cpl, sendCommand); BIND_M(Cpl, getPlayerInfo);
  BIND_M(Pi, getLatency); BIND_M(Pi, getGameMode); BIND_M(Gt, getId);
  BIND_M(Liv, getEffect); BIND_M(Liv, getItemBySlot); BIND_M(Is, getEnchantments); BIND_M(Mei, getAmplifier);
  BIND_M(Lac, getDifficulty); BIND_M(Dif, getId); BIND_M(Ien, entrySet); BIND_M(Hol, getRegisteredName);
  BIND_M(Pl, getAttackStrengthScale);
  // optional: a miss only disables Instant Lunge, never client init
  M_Gm_piercingAttack = mth(C_Gm, M::Gm::m_piercingAttack, M::Gm::md_piercingAttack);
  M_Dcg_get = mth(C_Dcg, M::Dcg::m_get, M::Dcg::md_get);
  SF_Dcs_piercing = sfld(C_Dcs, M::Dcs::sf_PIERCING_WEAPON, M::Dcs::sfd_PIERCING_WEAPON);
  clearEx();
  int badBinds = 0;
  for (auto& b : binds)
    if (!b.second) {
      dlogf("mcapi: bind failed: %s", b.first);
      badBinds++;
    }
  if (badBinds) {
    dlogf("mcapi: %d of %d binds failed", badBinds, (int)binds.size());
    return false;
  }

  SF_Atr_entityRange = sfld(C_Atr, M::Atr::sf_ENTITY_INTERACTION_RANGE, M::Atr::sfd_ENTITY_INTERACTION_RANGE);
  SF_Atr_blockRange = sfld(C_Atr, M::Atr::sf_BLOCK_INTERACTION_RANGE, M::Atr::sfd_BLOCK_INTERACTION_RANGE);
  SF_Atr_attackSpeed = sfld(C_Atr, M::Atr::sf_ATTACK_SPEED, M::Atr::sfd_ATTACK_SPEED);
  // explosion damage inputs (optional: a miss only zeroes them, never fails init)
  SF_Atr_toughness = sfld(C_Atr, M::Atr::sf_ARMOR_TOUGHNESS, M::Atr::sfd_ARMOR_TOUGHNESS);
  SF_Mfx_resistance = sfld(C_Mfx, M::Mfx::sf_RESISTANCE, M::Mfx::sfd_RESISTANCE);
  SF_Mfx_strength = sfld(C_Mfx, M::Mfx::sf_STRENGTH, M::Mfx::sfd_STRENGTH);
  SF_Mfx_weakness = sfld(C_Mfx, M::Mfx::sf_WEAKNESS, M::Mfx::sfd_WEAKNESS);
  SF_Eqs_slot[0] = sfld(C_Eqs, M::Eqs::sf_HEAD, M::Eqs::sfd_HEAD);
  SF_Eqs_slot[1] = sfld(C_Eqs, M::Eqs::sf_CHEST, M::Eqs::sfd_CHEST);
  SF_Eqs_slot[2] = sfld(C_Eqs, M::Eqs::sf_LEGS, M::Eqs::sfd_LEGS);
  SF_Eqs_slot[3] = sfld(C_Eqs, M::Eqs::sf_FEET, M::Eqs::sfd_FEET);
  C_O2IEntry = load("it.unimi.dsi.fastutil.objects.Object2IntMap$Entry");
  if (C_O2IEntry) {
    M_O2IEntry_getKey = mth(C_O2IEntry, "getKey", "()Ljava/lang/Object;");
    M_O2IEntry_getIntValue = mth(C_O2IEntry, "getIntValue", "()I");
  }
  SF_Reg_ITEM = sfld(C_Reg, M::Reg::sf_ITEM, M::Reg::sfd_ITEM);
  SF_Reg_ENTITY_TYPE = sfld(C_Reg, M::Reg::sf_ENTITY_TYPE, M::Reg::sfd_ENTITY_TYPE);
  SF_Reg_BLOCK = sfld(C_Reg, M::Reg::sf_BLOCK, M::Reg::sfd_BLOCK);
  SF_Cv_HIDDEN = sfld(C_Cv, M::Cv::sf_HIDDEN, M::Cv::sfd_HIDDEN);
  SF_Cv_FULL = sfld(C_Cv, M::Cv::sf_FULL, M::Cv::sfd_FULL);
  SF_Cv_SYSTEM = sfld(C_Cv, M::Cv::sf_SYSTEM, M::Cv::sfd_SYSTEM);
  SF_Tmv_NEVER = sfld(C_Tmv, M::Tmv::sf_NEVER, M::Tmv::sfd_NEVER);
  SF_Tmv_ALWAYS = sfld(C_Tmv, M::Tmv::sf_ALWAYS, M::Tmv::sfd_ALWAYS);
  SF_Ck_QUICK_MOVE = sfld(C_Ck, M::Ck::sf_QUICK_MOVE, M::Ck::sfd_QUICK_MOVE);
  SF_Ck_SWAP = sfld(C_Ck, M::Ck::sf_SWAP, M::Ck::sfd_SWAP);
  SF_Ck_PICKUP = sfld(C_Ck, M::Ck::sf_PICKUP, M::Ck::sfd_PICKUP);
  SF_Ck_THROW = sfld(C_Ck, M::Ck::sf_THROW, M::Ck::sfd_THROW);
  SF_Ih_MAIN = sfld(C_Ih, M::Ih::sf_MAIN_HAND, M::Ih::sfd_MAIN_HAND);
  SF_Ih_OFF = sfld(C_Ih, M::Ih::sf_OFF_HAND, M::Ih::sfd_OFF_HAND);
  SF_Gpr_FAST = sfld(C_Gpr, M::Gpr::sf_FAST, M::Gpr::sfd_FAST);
  SF_Gpr_FANCY = sfld(C_Gpr, M::Gpr::sf_FANCY, M::Gpr::sfd_FANCY);
  SF_Props_CHARGES = sfld(C_Props, M::Props::sf_CHARGES, M::Props::sfd_CHARGES);
  CT_Bp = mth(C_Bp, "<init>", M::BpC::cd_ctor);
  CT_Bhr = mth(C_Bhr, "<init>", M::BhrC::cd_ctor);
  CT_Ehr = mth(C_Ehr, "<init>", M::EhrC::cd_ctor);
  CT_V3 = mth(C_V3, "<init>", M::V3C::cd_ctor);
  CT_Rp = mth(C_Rp, "<init>", M::Rp::cd_ctor);
  CT_Inp = mth(C_Inp, "<init>", M::Inp::cd_ctor);
  SM_Bhr_miss = e->GetStaticMethodID(C_Bhr, M::Bhr::m_miss, M::Bhr::md_miss);
  clearEx();
  if (!SF_Atr_entityRange || !SF_Atr_blockRange || !SF_Atr_attackSpeed || !SF_Reg_ITEM || !SF_Reg_ENTITY_TYPE || !SF_Reg_BLOCK ||
      !SF_Cv_HIDDEN || !SF_Cv_FULL || !SF_Cv_SYSTEM || !SF_Tmv_NEVER || !SF_Tmv_ALWAYS ||
      !SF_Ck_QUICK_MOVE || !SF_Ck_SWAP || !SF_Ck_PICKUP || !SF_Ck_THROW || !SF_Ih_MAIN || !SF_Ih_OFF ||
      !SF_Gpr_FAST || !SF_Gpr_FANCY || !SF_Props_CHARGES || !C_Integer || !M_Integer_intValue ||
      !C_Double || !CT_Double ||
      !CT_Bp || !CT_Bhr || !CT_Ehr || !CT_V3 || !CT_Rp || !CT_Inp || !SM_Bhr_miss) {
    dlogf("static/ctor lookup failed"); return false;
  }

  inited = true;
  dlogf("mcapi init OK (424 names)");
  return true;
}

bool ready() { return inited && mc() != nullptr; }

// ---------------------------------------------------------------- local-frame management
// The whole render frame (snapshot + behaviors + menu) runs inside one local frame;
// popping it frees every local ref created during the frame in one call.
bool frameBegin() { return jvm::env->PushLocalFrame(512) == JNI_OK; }
void frameEnd() { jvm::env->PopLocalFrame(nullptr); }

// ---------------------------------------------------------------- singletons
jobject mc() {
  if (!inited || !C_Mc || !M_Mc_getInstance) return nullptr; // a null method ID is a crash inside HotSpot
  JNIEnv* e = jvm::env;
  if (G_mc) return G_mc;
  jobject inst = e->CallStaticObjectMethod(C_Mc, M_Mc_getInstance);
  clearEx();
  if (!inst) return nullptr;
  G_mc = e->NewGlobalRef(inst);
  e->DeleteLocalRef(inst);
  return G_mc;
}
jobject player() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_player) : nullptr; }
jobject level() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_level) : nullptr; }
jobject options() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_options) : nullptr; }
jobject gameMode() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_gameMode) : nullptr; }
jobject window() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_window) : nullptr; }
jobject server() { jobject m = mc(); return m ? jvm::env->GetObjectField(m, F_Mc_singleplayerServer) : nullptr; }

// ---------------------------------------------------------------- reads
Vec3 vec3(jobject v) {
  if (!v) return {};
  JNIEnv* e = jvm::env;
  return Vec3((float)e->GetDoubleField(v, F_V3_x), (float)e->GetDoubleField(v, F_V3_y), (float)e->GetDoubleField(v, F_V3_z));
}
Vec2 vec2(jobject v) {
  if (!v) return {};
  JNIEnv* e = jvm::env;
  return Vec2(e->GetFloatField(v, F_V2_x), e->GetFloatField(v, F_V2_y));
}
float   getFloat(jobject o, jfieldID f) { return o && f ? jvm::env->GetFloatField(o, f) : 0.f; }
double  getDouble(jobject o, jfieldID f) { return o && f ? jvm::env->GetDoubleField(o, f) : 0.0; }
int     getInt(jobject o, jfieldID f) { return o && f ? jvm::env->GetIntField(o, f) : 0; }
long    getLong(jobject o, jfieldID f) { return o && f ? jvm::env->GetLongField(o, f) : 0; }
bool    getBool(jobject o, jfieldID f) { return o && f ? jvm::env->GetBooleanField(o, f) : false; }
jobject callObj(jobject o, jmethodID m) {
  if (!o || !m) return nullptr;
  jobject r = jvm::env->CallObjectMethod(o, m);
  if (jvm::env->ExceptionCheck()) { jvm::env->ExceptionClear(); return nullptr; }
  return r;
}
float  callFloat(jobject o, jmethodID m) {
  if (!o || !m) return 0.f;
  float r = jvm::env->CallFloatMethod(o, m);
  if (jvm::env->ExceptionCheck()) { jvm::env->ExceptionClear(); return 0.f; }
  return r;
}
int    callInt(jobject o, jmethodID m) {
  if (!o || !m) return 0;
  int r = jvm::env->CallIntMethod(o, m);
  if (jvm::env->ExceptionCheck()) { jvm::env->ExceptionClear(); return 0; }
  return r;
}
bool   callBool(jobject o, jmethodID m) {
  if (!o || !m) return false;
  bool r = jvm::env->CallBooleanMethod(o, m);
  if (jvm::env->ExceptionCheck()) { jvm::env->ExceptionClear(); return false; }
  return r;
}

std::string itemStackName(jobject stack) {
  if (!stack) return {};
  JNIEnv* e = jvm::env;
  jobject item = e->CallObjectMethod(stack, M_Is_getItem);
  clearEx();
  if (!item) return {};
  jobject reg = e->GetStaticObjectField(C_Reg, SF_Reg_ITEM);
  if (!reg) return {};
  jobject id = e->CallObjectMethod(reg, M_Rgy_getKey, item);
  clearEx();
  if (!id) return {};
  jstring s = (jstring)e->CallObjectMethod(id, M_Rl_toShortString);
  clearEx();
  return jvm::toStr(s);
}

std::string entityTypeName(jobject entity) {
  if (!entity) return {};
  JNIEnv* e = jvm::env;
  jobject type = e->GetObjectField(entity, F_Ent_type);
  if (!type) return {};
  jobject reg = e->GetStaticObjectField(C_Reg, SF_Reg_ENTITY_TYPE);
  if (!reg) return {};
  jobject id = e->CallObjectMethod(reg, M_Rgy_getKey, type);
  clearEx();
  if (!id) return {};
  jstring s = (jstring)e->CallObjectMethod(id, M_Rl_toShortString);
  clearEx();
  return jvm::toStr(s);
}

static bool isPlayerObj(jobject ent) { return jvm::env->IsInstanceOf(ent, C_Acp); }
static bool isItemObj(jobject ent) { return jvm::env->IsInstanceOf(ent, C_Ie); }
// The server disconnects a client that attacks an item, XP orb, arrow or itself
// ("Attempting to attack an invalid entity"): never send one.
bool isAttackable(jobject ent) {
  if (!ent || isItemObj(ent)) return false;
  std::string t = entityTypeName(ent);
  return !contains(t, "experience_orb") && !contains(t, "arrow") && !contains(t, "trident");
}
static bool isLivingObj(jobject ent) { return jvm::env->IsInstanceOf(ent, C_Liv); }

// Explosion-damage inputs for a living entity (reference DamageUtil): armor
// toughness attribute, Resistance level (amplifier + 1), and protection EPF
// vs explosions = sum over armor of Protection + 2 x Blast Protection.
static void readBlastInputs(jobject living, float& tough, int& res, int& epf) {
  JNIEnv* e = jvm::env;
  tough = 0; res = 0; epf = 0;
  if (!living) return;
  if (SF_Atr_toughness) {
    jobject attr = e->GetStaticObjectField(C_Atr, SF_Atr_toughness);
    jobject attrs = e->CallObjectMethod(living, M_Liv_getAttributes);
    clearEx();
    if (attr && attrs) {
      jobject inst = e->CallObjectMethod(attrs, M_Amap_getInstance, attr);
      clearEx();
      if (inst) { tough = (float)e->CallDoubleMethod(inst, M_Ainst_getValue); clearEx(); e->DeleteLocalRef(inst); }
    }
    if (attrs) e->DeleteLocalRef(attrs);
    if (attr) e->DeleteLocalRef(attr);
  }
  if (SF_Mfx_resistance) {
    jobject eff = nullptr;
    if (jobject holder = e->GetStaticObjectField(C_Mfx, SF_Mfx_resistance)) {
      eff = e->CallObjectMethod(living, M_Liv_getEffect, holder);
      clearEx();
      e->DeleteLocalRef(holder);
    }
    if (eff) { res = e->CallIntMethod(eff, M_Mei_getAmplifier) + 1; clearEx(); e->DeleteLocalRef(eff); }
  }
  if (!M_O2IEntry_getKey || !M_O2IEntry_getIntValue) return;
  for (jfieldID slotF : SF_Eqs_slot) {
    if (!slotF) continue;
    jobject slot = e->GetStaticObjectField(C_Eqs, slotF);
    jobject st = slot ? e->CallObjectMethod(living, M_Liv_getItemBySlot, slot) : nullptr;
    clearEx();
    jobject ench = st ? e->CallObjectMethod(st, M_Is_getEnchantments) : nullptr;
    clearEx();
    jobject set = ench ? e->CallObjectMethod(ench, M_Ien_entrySet) : nullptr;
    clearEx();
    jobject it = set ? e->CallObjectMethod(set, M_Iterable_iterator) : nullptr;
    clearEx();
    while (it && e->CallBooleanMethod(it, M_Iterator_hasNext)) {
      clearEx();
      jobject entry = e->CallObjectMethod(it, M_Iterator_next);
      clearEx();
      if (!entry) break;
      jobject holder = e->CallObjectMethod(entry, M_O2IEntry_getKey);
      int lvl = e->CallIntMethod(entry, M_O2IEntry_getIntValue);
      clearEx();
      std::string n = holder ? jvm::toStr((jstring)e->CallObjectMethod(holder, M_Hol_getRegisteredName)) : "";
      clearEx();
      if (n == "minecraft:protection") epf += lvl;
      else if (n == "minecraft:blast_protection") epf += 2 * lvl;
      if (holder) e->DeleteLocalRef(holder);
      e->DeleteLocalRef(entry);
    }
    clearEx();
    for (jobject r : { it, set, ench, st, slot }) if (r) e->DeleteLocalRef(r);
  }
}

// Heart Indicators Math inputs. Only while that module is on: per-frame JNI per player.
static bool wantHeartInputs() {
  Module* m = client().mm().byId("heart-indicators-math");
  return m && m->enabled.load();
}

static void readEnchants(jobject st, GearInfo& g) {
  JNIEnv* e = jvm::env;
  if (!st || !M_O2IEntry_getKey || !M_O2IEntry_getIntValue) return;
  jobject ench = e->CallObjectMethod(st, M_Is_getEnchantments);
  clearEx();
  jobject set = ench ? e->CallObjectMethod(ench, M_Ien_entrySet) : nullptr;
  clearEx();
  jobject it = set ? e->CallObjectMethod(set, M_Iterable_iterator) : nullptr;
  clearEx();
  while (it && e->CallBooleanMethod(it, M_Iterator_hasNext)) {
    clearEx();
    jobject entry = e->CallObjectMethod(it, M_Iterator_next);
    clearEx();
    if (!entry) break;
    jobject holder = e->CallObjectMethod(entry, M_O2IEntry_getKey);
    int lvl = e->CallIntMethod(entry, M_O2IEntry_getIntValue);
    clearEx();
    std::string n = holder ? jvm::toStr((jstring)e->CallObjectMethod(holder, M_Hol_getRegisteredName)) : "";
    clearEx();
    if (n == "minecraft:protection") g.protection += lvl;
    else if (n == "minecraft:fire_protection") g.fireProt += lvl;
    else if (n == "minecraft:feather_falling") g.featherFall += lvl;
    else if (n == "minecraft:projectile_protection") g.projProt += lvl;
    else if (n == "minecraft:blast_protection") g.blastProt += lvl;
    else if (n == "minecraft:sharpness") g.sharpness += lvl;
    else if (n == "minecraft:power") g.power += lvl;
    else if (n == "minecraft:density") g.density += lvl;
    else if (n == "minecraft:breach") g.breach += lvl;
    if (holder) e->DeleteLocalRef(holder);
    e->DeleteLocalRef(entry);
  }
  clearEx();
  for (jobject r : { it, set, ench }) if (r) e->DeleteLocalRef(r);
}

static int effectLevel(jobject living, jfieldID field) {
  JNIEnv* e = jvm::env;
  if (!field) return 0;
  int lvl = 0;
  if (jobject holder = e->GetStaticObjectField(C_Mfx, field)) {
    jobject eff = e->CallObjectMethod(living, M_Liv_getEffect, holder);
    clearEx();
    if (eff) { lvl = e->CallIntMethod(eff, M_Mei_getAmplifier) + 1; clearEx(); e->DeleteLocalRef(eff); }
    e->DeleteLocalRef(holder);
  }
  return lvl;
}

static ItemStackInfo readStack(jobject st);

static void readGear(jobject living, GearInfo& g) {
  JNIEnv* e = jvm::env;
  for (int i = 0; i < 4; i++) {
    if (!SF_Eqs_slot[i]) continue;
    jobject slot = e->GetStaticObjectField(C_Eqs, SF_Eqs_slot[i]);
    jobject st = slot ? e->CallObjectMethod(living, M_Liv_getItemBySlot, slot) : nullptr;
    clearEx();
    if (st) { g.armor[i] = readStack(st).itemName; readEnchants(st, g); e->DeleteLocalRef(st); }
    if (slot) e->DeleteLocalRef(slot);
  }
  if (jobject st = e->CallObjectMethod(living, M_Liv_getMainHandItem)) { readEnchants(st, g); e->DeleteLocalRef(st); }
  clearEx();
  g.strength = effectLevel(living, SF_Mfx_strength);
  g.weakness = effectLevel(living, SF_Mfx_weakness);
}

static void readDamageEvent(jobject living, EntityInfo& ei) {
  JNIEnv* e = jvm::env;
  ei.dmgStamp = e->GetLongField(living, F_Liv_lastDamageStamp);
  clearEx();
  jobject src = e->CallObjectMethod(living, M_Liv_getLastDamageSource);
  clearEx();
  if (!src) return;
  if (jobject h = e->CallObjectMethod(src, M_Ds_typeHolder)) {
    ei.dmgType = jvm::toStr((jstring)e->CallObjectMethod(h, M_Hol_getRegisteredName));
    e->DeleteLocalRef(h);
  }
  clearEx();
  if (jobject a = e->CallObjectMethod(src, M_Ds_getEntity)) { ei.dmgAttacker = e->GetIntField(a, F_Ent_id); e->DeleteLocalRef(a); }
  clearEx();
  if (jobject d = e->CallObjectMethod(src, M_Ds_getDirectEntity)) { ei.dmgDirect = e->GetIntField(d, F_Ent_id); e->DeleteLocalRef(d); }
  clearEx();
  if (jobject pos = e->CallObjectMethod(src, M_Ds_getSourcePosition)) { ei.dmgHasPos = true; ei.dmgPos = vec3(pos); e->DeleteLocalRef(pos); }
  clearEx();
  e->DeleteLocalRef(src);
}

EntKind classify(jobject entity, const std::string& typeName) {
  if (isPlayerObj(entity)) return EntKind::Player;
  if (isItemObj(entity)) return EntKind::Item;
  if (!isLivingObj(entity)) {
    if (contains(typeName, "fireball") || contains(typeName, "firework") || contains(typeName, "shulker_bullet") ||
        contains(typeName, "dragon_fireball") || contains(typeName, "wind_charge") || contains(typeName, "wither_skull"))
      return EntKind::Fireball;
    if (contains(typeName, "arrow") || contains(typeName, "trident") || contains(typeName, "snowball") ||
        contains(typeName, "ender_pearl") || contains(typeName, "egg") || contains(typeName, "potion"))
      return EntKind::Projectile;
    if (contains(typeName, "end_crystal")) return EntKind::Crystal;
    return EntKind::Other;
  }
  static const char* hostile[] = {
    "zombie", "skeleton", "creeper", "spider", "enderman", "witch", "blaze", "piglin", "hoglin", "zoglin", "drowned",
    "husk", "stray", "phantom", "pillager", "vindicator", "ravager", "evoker", "vex", "guardian", "elder_guardian",
    "shulker", "silverfish", "slime", "magma_cube", "ghast", "wither_skeleton", "zombie_villager", "breeze",
    "bogged", "creaking", "wither", "ender_dragon", "illusioner", "giant"
  };
  for (const char* h : hostile) if (contains(typeName, h)) return EntKind::Hostile;
  return EntKind::Passive;
}

// ---------------------------------------------------------------- entity handle pool
struct HandleEntry { jobject gref; uint64_t handle; uint64_t lastSeen; };
static std::vector<HandleEntry> g_handles;
static uint64_t g_nextHandle = 1;
static uint64_t g_frameNo = 0;

uint64_t handleFor(jobject entity, bool* isNew) {
  JNIEnv* e = jvm::env;
  for (auto& h : g_handles) {
    if (h.gref && e->IsSameObject(h.gref, entity)) { h.lastSeen = g_frameNo; if (isNew) *isNew = false; return h.handle; }
  }
  jobject g = e->NewGlobalRef(entity);
  if (!g) { if (isNew) *isNew = false; return 0; }
  uint64_t handle = g_nextHandle++;
  g_handles.push_back({g, handle, g_frameNo});
  if (g_handles.size() > 1200) { // hard cap
    e->DeleteGlobalRef(g_handles[0].gref);
    g_handles.erase(g_handles.begin());
  }
  if (isNew) *isNew = true;
  return handle;
}
void pruneHandles() {
  JNIEnv* e = jvm::env;
  for (size_t i = 0; i < g_handles.size();) {
    if (g_handles[i].lastSeen + 2 < g_frameNo || !g_handles[i].gref) {
      e->DeleteGlobalRef(g_handles[i].gref);
      g_handles.erase(g_handles.begin() + i);
    } else i++;
  }
}
jobject handleEntity(uint64_t handle) {
  for (auto& h : g_handles) if (h.handle == handle) return h.gref;
  return nullptr;
}

// ---------------------------------------------------------------- snapshot pieces
static ItemStackInfo readStack(jobject stack) {
  ItemStackInfo r;
  if (!stack) return r;
  JNIEnv* e = jvm::env;
  jboolean empty = e->CallBooleanMethod(stack, M_Is_isEmpty);
  if (e->ExceptionCheck()) { e->ExceptionClear(); return r; }
  if (empty) return r;
  r.empty = false;
  r.count = callInt(stack, M_Is_getCount);
  r.damage = (float)callInt(stack, M_Is_getDamageValue); // ()I descriptor: read as int
  r.enchanted = callBool(stack, M_Is_isEnchanted);
  r.itemName = itemStackName(stack);
  jobject hover = callObj(stack, M_Is_getHoverName);
  if (hover) {
    jstring s = (jstring)e->CallObjectMethod(hover, M_Cmp_getString, (jint)256); // getString(int maxLength)
    if (e->ExceptionCheck()) e->ExceptionClear();
    r.display = jvm::toStr(s);
  }
  return r;
}

static std::string profileName(jobject playerEntity) {
  JNIEnv* e = jvm::env;
  jobject prof = e->CallObjectMethod(playerEntity, M_Pl_getGameProfile);
  clearEx();
  if (!prof) return {};
  jstring s = (jstring)e->CallObjectMethod(prof, M_GameProfile_getName);
  clearEx();
  return jvm::toStr(s);
}

static jobject listGet(jobject list, int i) { return jvm::env->CallObjectMethod(list, M_List_get, (jint)i); }
static int listSize(jobject list) { return jvm::env->CallIntMethod(list, M_List_size); }

static void fillPlayer(PlayerInfo& p, jobject pl) {
  JNIEnv* e = jvm::env;
  p.pos = vec3(e->GetObjectField(pl, F_Ent_position));
  p.prevPos = Vec3((float)getDouble(pl, F_Ent_xo), (float)getDouble(pl, F_Ent_yo), (float)getDouble(pl, F_Ent_zo));
  // getEyePosition(1.0) -- getEyeHeight takes an EntityPose arg; the eye vector avoids it
  {
    jobject ev = e->CallObjectMethod(pl, M_Ent_getEyePosition, (jfloat)1.f);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (ev) { p.eye = vec3(ev); e->DeleteLocalRef(ev); }
    else p.eye = Vec3(p.pos.x, p.pos.y + 1.62f, p.pos.z);
  }
  p.yaw = getFloat(pl, F_Ent_yRot);
  p.pitch = getFloat(pl, F_Ent_xRot);
  p.velocity = vec3(e->GetObjectField(pl, F_Ent_deltaMovement));
  p.health = callFloat(pl, M_Liv_getHealth);
  p.maxHealth = callFloat(pl, M_Liv_getMaxHealth);
  p.absorption = callFloat(pl, M_Liv_getAbsorptionAmount); // a Player's lives in entity data, not the field
  p.id = getInt(pl, F_Ent_id);
  p.ageTicks = getInt(pl, F_Ent_tickCount);
  p.armor = (float)callInt(pl, M_Liv_getArmorValue); // ()I descriptor: read as int
  p.hurtTime = getInt(pl, F_Liv_hurtTime);
  p.onGround = getBool(pl, F_Ent_onGround);
  p.sprinting = callBool(pl, M_Ent_isSprinting);
  p.sneaking = callBool(pl, M_Ent_isShiftKeyDown);
  p.usingItem = callBool(pl, M_Liv_isUsingItem);
  p.inWater = callBool(pl, M_Ent_isInWater);
  p.burning = callBool(pl, M_Ent_isOnFire);
  jobject food = callObj(pl, M_Pl_getFoodData);
  if (food) p.food = callInt(food, M_Fd_getFoodLevel);

  jobject inv = callObj(pl, M_Pl_getInventory);
  if (inv) {
    p.hotbarIndex = callInt(inv, M_Inv_getSelectedSlot);
    // NonNullList<ItemStack>: indices 0-8 are the hotbar, 9-35 the main inventory
    jobject items = callObj(inv, M_Inv_getNonEquipmentItems);
    if (items) {
      int n = listSize(items); clearEx();
      for (int i = 0; i < 9 && i < n; i++) {
        jobject st = listGet(items, i); clearEx();
        p.hotbar[i] = readStack(st);
        if (st) e->DeleteLocalRef(st);
      }
      for (int i = 9; i < 36 && i < n; i++) {
        jobject st = listGet(items, i); clearEx();
        p.mainInv[i - 9] = readStack(st);
        if (st) e->DeleteLocalRef(st);
      }
      e->DeleteLocalRef(items);
    }
    jobject off = callObj(pl, M_Liv_getOffhandItem);
    if (off) { p.offhand = readStack(off); e->DeleteLocalRef(off); }
    e->DeleteLocalRef(inv);
  }
  int hi = std::max(0, std::min(8, p.hotbarIndex));
  const ItemStackInfo& held = p.hotbar[hi];
  if (!held.empty) {
    p.heldName = held.itemName;
    // axes only count as weapons while the Options module says so
    bool axesAreWeapons = false;
    {
      Module* om = client().mm().byId("options");
      axesAreWeapons = om && om->enabled.load() && om->bval("options-axes-are-weapons");
    }
    p.holdingWeapon = contains(held.itemName, "sword") || contains(held.itemName, "trident") ||
                     contains(held.itemName, "mace") ||
                     (axesAreWeapons && contains(held.itemName, "axe"));
    p.holdingBlock = contains(held.itemName, "block") || contains(held.itemName, "wool") || contains(held.itemName, "planks") ||
                    contains(held.itemName, "dirt") || contains(held.itemName, "stone") || contains(held.itemName, "sand") ||
                    contains(held.itemName, "glass") || contains(held.itemName, "obsidian") || contains(held.itemName, "wood") ||
                    contains(held.itemName, "cobblestone");
    p.holdingProjectile = contains(held.itemName, "pearl") || contains(held.itemName, "snowball") ||
                          contains(held.itemName, "egg") || contains(held.itemName, "bow") ||
                          contains(held.itemName, "trident") || contains(held.itemName, "potion") ||
                          contains(held.itemName, "crossbow");
  }
}

// Scoreboard team color as 0xAARRGGBB (0xFFFFFFFF when the team has none).
static uint32_t readTeamColorRaw(jobject team) {
  JNIEnv* e = jvm::env;
  if (!team) return 0xFFFFFFFFu;
  jobject color = e->CallObjectMethod(team, M_Tm_getColor);
  clearEx();
  if (!color) return 0xFFFFFFFFu;
  jobject boxed = e->CallObjectMethod(color, M_Cf_getColor);
  clearEx();
  e->DeleteLocalRef(color);
  if (!boxed) return 0xFFFFFFFFu;
  static jmethodID intValue = nullptr; // java.lang.Integer.intValue()
  if (!intValue) {
    jclass ic = e->FindClass("java/lang/Integer"); clearEx();
    if (ic) intValue = mth(ic, "intValue", "()I");
  }
  uint32_t out = 0xFFFFFFFFu;
  if (intValue) {
    uint32_t rgb = (uint32_t)e->CallIntMethod(boxed, intValue);
    out = 0xFF000000u | (rgb == 0xFFFFFFu ? 0xFEFEFEu : rgb); // pure white is the "no team" value
    clearEx();
  }
  e->DeleteLocalRef(boxed);
  return out;
}

void buildSnapshot(GameSnapshot& snap) {
  JNIEnv* e = jvm::env;
  g_frameNo++;
  snap.time = nowMs();
  snap.entities.clear();
  snap.items.clear();
  snap.chat.clear();
  snap.containerSlots.clear();

  jobject m = mc();
  if (!m) { snap.inGame = false; return; }
  jobject pl = player();
  jobject lv = level();
  snap.inGame = pl != nullptr && lv != nullptr;
  snap.fps = callInt(m, M_Mc_getFps);

  jobject win = window();
  if (win) {
    snap.windowW = callInt(win, M_Win_getScreenWidth);
    snap.windowH = callInt(win, M_Win_getScreenHeight);
  }
  jobject scr = e->GetObjectField(m, F_Mc_screen);
  clearEx();
  snap.onScreen = scr != nullptr;

  if (!snap.inGame) { if (scr) e->DeleteLocalRef(scr); return; }

  fillPlayer(snap.self, pl);

  // ---- camera + fov + partial tick
  jobject gr = e->GetObjectField(m, F_Mc_gameRenderer);
  jobject dt = e->GetObjectField(m, F_Mc_deltaTracker);
  float partial = dt ? e->CallFloatMethod(dt, M_Dt_getGameTimeDeltaPartialTick, (jboolean)true) : 0.f;
  if (dt) e->DeleteLocalRef(dt);
  clearEx();
  snap.tickDelta = partial;
  if (gr) {
    jobject cam = e->GetObjectField(gr, F_Gr_mainCamera);
    if (cam) {
      snap.cameraEye = vec3(e->GetObjectField(cam, F_Cam_position));
      snap.cameraPitch = getFloat(cam, F_Cam_xRot);
      snap.cameraYaw = getFloat(cam, F_Cam_yRot);
      // getFov(Camera, partialTick, useFovSetting) -> degrees
      snap.fovY = e->CallFloatMethod(gr, M_Gr_getFov, cam, (jfloat)partial, (jboolean)true);
      clearEx();
      e->DeleteLocalRef(cam);
    }
    e->DeleteLocalRef(gr);
  }

  // ---- scoreboard + own team (teammate/team color support)
  jobject scoreboard = callObj(lv, M_Lvl_getScoreboard);
  std::string selfName = profileName(pl);
  jobject selfTeam = nullptr;
  if (scoreboard && !selfName.empty()) {
    jstring jn = jvm::str(selfName.c_str());
    selfTeam = e->CallObjectMethod(scoreboard, M_Sb_getPlayersTeam, jn);
    clearEx();
    e->DeleteLocalRef(jn);
  }
  snap.self.teamColor = readTeamColorRaw(selfTeam); // Teams module "Color" mode matches against ours
  { // our server ping: the latency on our own tab-list entry
    jobject conn = e->GetObjectField(pl, F_Lp_connection);
    jobject uuid = e->GetObjectField(pl, F_Ent_uuid);
    clearEx();
    if (conn && uuid) {
      jobject info = e->CallObjectMethod(conn, M_Cpl_getPlayerInfo, uuid);
      clearEx();
      if (info) {
        snap.self.ping = e->CallIntMethod(info, M_Pi_getLatency);
        clearEx();
        e->DeleteLocalRef(info);
      }
    }
    if (uuid) e->DeleteLocalRef(uuid);
    if (conn) e->DeleteLocalRef(conn);
  }
  readBlastInputs(pl, snap.self.toughness, snap.self.resistance, snap.self.blastEpf);
  if (wantHeartInputs()) readGear(pl, snap.self.gear);
  if (jobject dif = e->CallObjectMethod(lv, M_Lac_getDifficulty)) { // explosion damage scales with it
    snap.difficulty = e->CallIntMethod(dif, M_Dif_getId);
    e->DeleteLocalRef(dif);
  }
  clearEx();
  // attack cooldown (1 = charged) + fall distance: crit / cooldown gates
  snap.self.attackStrength = e->CallFloatMethod(pl, M_Pl_getAttackStrengthScale, (jfloat)0.f);
  clearEx();
  snap.self.fallDistance = (float)getDouble(pl, F_Ent_fallDistance);

  // ---- level player list (anti-bot "not in player list")
  snap.playerNames.clear();
  {
    jobject players = e->GetObjectField(lv, F_Cl_players);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (players) {
      int n = listSize(players); clearEx();
      for (int i = 0; i < n && i < 64; i++) {
        jobject pe = listGet(players, i); clearEx();
        if (!pe) continue;
        std::string nm = profileName(pe);
        if (!nm.empty()) snap.playerNames.push_back(nm);
        e->DeleteLocalRef(pe);
      }
      e->DeleteLocalRef(players);
    }
  }

  // ---- entities (tabConn: tab-list lookups for players' ping / game mode)
  jobject tabConn = e->GetObjectField(pl, F_Lp_connection);
  clearEx();
  jobject iterable = callObj(lv, M_Cl_entitiesForRendering);
  if (iterable) {
    jobject it = e->CallObjectMethod(iterable, M_Iterable_iterator);
    clearEx();
    if (it) {
      int guard = 0;
      while (e->CallBooleanMethod(it, M_Iterator_hasNext)) {
        clearEx();
        if (guard++ > 4096) break;
        jobject ent = e->CallObjectMethod(it, M_Iterator_next);
        clearEx();
        if (!ent) continue;
        if (e->IsSameObject(ent, pl)) { e->DeleteLocalRef(ent); continue; }

        EntityInfo ei;
        ei.handle = handleFor(ent, nullptr);
        ei.id = getInt(ent, F_Ent_id);
        ei.typeName = entityTypeName(ent);
        ei.kind = classify(ent, ei.typeName);
        ei.pos = vec3(e->GetObjectField(ent, F_Ent_position));
        ei.prevPos = Vec3((float)getDouble(ent, F_Ent_xo), (float)getDouble(ent, F_Ent_yo), (float)getDouble(ent, F_Ent_zo));
        ei.yaw = getFloat(ent, F_Ent_yRot);
        ei.pitch = getFloat(ent, F_Ent_xRot);
        ei.dead = !callBool(ent, M_Ent_isAlive);
        ei.invisible = callBool(ent, M_Ent_isInvisible);
        ei.onGround = getBool(ent, F_Ent_onGround);
        ei.sprinting = callBool(ent, M_Ent_isSprinting);
        ei.sneaking = callBool(ent, M_Ent_isShiftKeyDown);
        ei.ageTicks = getInt(ent, F_Ent_tickCount);
        if (client().mm().isModuleEnabled("player-bypass")) fillActivityIdentity(ent, pl, ei);
        jobject bb = nullptr; // makeBoundingBox(Vec3) takes the entity position
        if (jobject pv = e->GetObjectField(ent, F_Ent_position)) {
          bb = e->CallObjectMethod(ent, M_Ent_makeBoundingBox, pv);
          e->DeleteLocalRef(pv);
        }
        clearEx();
        if (bb) {
          // AABB bounds are doubles (D) -- read with GetDoubleField, not float
          float w = (float)getDouble(bb, F_Ab_maxX) - (float)getDouble(bb, F_Ab_minX);
          float h = (float)getDouble(bb, F_Ab_maxY) - (float)getDouble(bb, F_Ab_minY);
          ei.size = Vec2(std::max(0.05f, w), std::max(0.05f, h));
          e->DeleteLocalRef(bb);
        }
        if (isLivingObj(ent)) {
          ei.health = callFloat(ent, M_Liv_getHealth);
          ei.maxHealth = callFloat(ent, M_Liv_getMaxHealth);
          ei.armor = (float)callInt(ent, M_Liv_getArmorValue);
          ei.absorption = callFloat(ent, M_Liv_getAbsorptionAmount);
          ei.hurtTime = getInt(ent, F_Liv_hurtTime);
          ei.usingItem = callBool(ent, M_Liv_isUsingItem);
          ei.blocking = callBool(ent, M_Liv_isBlocking);
          // explosion inputs for players only: per-frame JNI cost stays bounded
          if (ei.kind == EntKind::Player) {
            readBlastInputs(ent, ei.toughness, ei.resistance, ei.blastEpf);
            // held items: shield checks, nametags
            if (jobject st = callObj(ent, M_Liv_getMainHandItem)) { ei.mainHand = readStack(st).itemName; e->DeleteLocalRef(st); }
            if (jobject st = callObj(ent, M_Liv_getOffhandItem)) { ei.offHand = readStack(st).itemName; e->DeleteLocalRef(st); }
            if (wantHeartInputs()) { readGear(ent, ei.gear); readDamageEvent(ent, ei); }
          }
        }
        if (ei.kind == EntKind::Player) {
          ei.name = profileName(ent);
          ei.friend_ = friends.isFriend(ei.name);
          // anti-bot inputs: UUID version + the tab-list entry (ping, game mode)
          if (jobject uuid = e->GetObjectField(ent, F_Ent_uuid)) {
            if (M_UUID_version) { ei.uuidVersion = e->CallIntMethod(uuid, M_UUID_version); clearEx(); }
            if (tabConn) {
              jobject info = e->CallObjectMethod(tabConn, M_Cpl_getPlayerInfo, uuid);
              clearEx();
              if (info) {
                ei.inTab = true;
                ei.tabLatency = e->CallIntMethod(info, M_Pi_getLatency);
                clearEx();
                if (jobject gt = e->CallObjectMethod(info, M_Pi_getGameMode)) {
                  ei.tabGameMode = e->CallIntMethod(gt, M_Gt_getId);
                  clearEx();
                  e->DeleteLocalRef(gt);
                }
                clearEx();
                e->DeleteLocalRef(info);
              }
            }
            e->DeleteLocalRef(uuid);
          }
          if (scoreboard && !ei.name.empty()) {
            jstring jname = jvm::str(ei.name.c_str());
            jobject team = e->CallObjectMethod(scoreboard, M_Sb_getPlayersTeam, jname);
            clearEx();
            e->DeleteLocalRef(jname);
            if (team) {
              ei.teammate = selfTeam && e->IsSameObject(team, selfTeam);
              ei.teamColor = readTeamColorRaw(team);
              e->DeleteLocalRef(team);
            }
          }
        } else if (ei.kind == EntKind::Item) {
          jobject st = callObj(ent, M_Ie_getItem);
          if (st) {
            ItemStackInfo si = readStack(st);
            ei.stackCount = si.count;
            ei.name = si.empty ? ei.typeName : (si.display.empty() ? si.itemName : si.display);
            e->DeleteLocalRef(st);
          } else ei.name = ei.typeName;
        } else {
          size_t c = ei.typeName.find(':');
          ei.name = ei.typeName.substr(c == std::string::npos ? 0 : c + 1);
        }
        ei.distance = ei.pos.distTo(snap.cameraEye);
        snap.entities.push_back(ei);
        if (ei.kind == EntKind::Item) snap.items.push_back(ei);
        e->DeleteLocalRef(ent);
        if (snap.entities.size() >= 1024) break;
      }
      clearEx();
      e->DeleteLocalRef(it);
    }
    e->DeleteLocalRef(iterable);
  }
  if (tabConn) e->DeleteLocalRef(tabConn);
  pruneHandles();

  // ---- chat (last 64 lines)
  jobject gui = e->GetObjectField(m, F_Mc_gui);
  jobject chat = gui ? callObj(gui, M_Gui_getChat) : nullptr;
  if (chat) {
    jobject all = e->GetObjectField(chat, F_Cc_allMessages);
    if (all) {
      int n = listSize(all); clearEx();
      for (int i = std::max(0, n - 64); i < n; i++) {
        jobject gm = listGet(all, i); clearEx();
        if (!gm) continue;
        ChatLine cl;
        cl.addedTime = (uint64_t)(uint32_t)getInt(gm, F_Gm2_addedTime);
        jobject content = e->GetObjectField(gm, F_Gm2_content);
        if (content) {
          jstring s = (jstring)e->CallObjectMethod(content, M_Cmp_getString, (jint)256); // getString(int maxLength)
          if (e->ExceptionCheck()) e->ExceptionClear();
          cl.text = jvm::toStr(s);
        }
        snap.chat.push_back(cl);
        e->DeleteLocalRef(gm);
      }
      e->DeleteLocalRef(all);
    }
    e->DeleteLocalRef(chat);
  }
  if (gui) e->DeleteLocalRef(gui);

  // ---- open container slots
  if (scr && e->IsInstanceOf(scr, C_Acs)) {
    jobject menu = e->GetObjectField(scr, F_Acs_menu);
    clearEx();
    if (menu) {
      snap.openContainerId = getInt(menu, F_Acm_containerId);
      jobject slots = e->GetObjectField(menu, F_Acm_slots);
      clearEx();
      if (slots) {
        int n = listSize(slots); clearEx();
        snap.openContainerSize = n;
        for (int i = 0; i < n && i < 128; i++) {
          jobject slot = listGet(slots, i); clearEx();
          if (!slot) { snap.containerSlots.push_back({}); continue; }
          if (callBool(slot, M_Slot_hasItem)) {
            jobject st = callObj(slot, M_Slot_getItem);
            snap.containerSlots.push_back(readStack(st));
            if (st) e->DeleteLocalRef(st);
          } else snap.containerSlots.push_back({});
          e->DeleteLocalRef(slot);
        }
        e->DeleteLocalRef(slots);
      }
      e->DeleteLocalRef(menu);
    }
  }
  if (selfTeam) e->DeleteLocalRef(selfTeam);
  if (scoreboard) e->DeleteLocalRef(scoreboard);
  if (scr) e->DeleteLocalRef(scr);
}

// ---------------------------------------------------------------- misc helpers
bool holdingWeapon(const GameSnapshot& s) { return s.self.holdingWeapon; }
bool holdingBlockLike(const GameSnapshot& s) { return s.self.holdingBlock; }

bool blockAtWorld(const Vec3& p) {
  JNIEnv* e = jvm::env;
  jobject lv = level();
  if (!lv) return false;
  jobject bp = e->NewObject(C_Bp, CT_Bp, (jint)(int)std::floor(p.x), (jint)(int)std::floor(p.y), (jint)(int)std::floor(p.z));
  clearEx();
  if (!bp) return false;
  jobject state = e->CallObjectMethod(lv, M_Bg_getBlockState, bp);
  clearEx();
  bool solid = false;
  if (state) {
    solid = !callBool(state, M_Bsb_isAir);
    e->DeleteLocalRef(state);
  }
  e->DeleteLocalRef(bp);
  return solid;
}

// BlockState at a world position (local ref, caller deletes; nullptr if unavailable).
static jobject blockStateObj(const Vec3& p) {
  JNIEnv* e = jvm::env;
  jobject lv = level();
  if (!lv) return nullptr;
  jobject bp = e->NewObject(C_Bp, CT_Bp, (jint)(int)std::floor(p.x), (jint)(int)std::floor(p.y), (jint)(int)std::floor(p.z));
  clearEx();
  if (!bp) return nullptr;
  jobject state = e->CallObjectMethod(lv, M_Bg_getBlockState, bp);
  clearEx();
  e->DeleteLocalRef(bp);
  return state;
}

// Blocks.<UPPER_SNAKE> static cache (global refs; registry path -> Block).
static std::unordered_map<std::string, jobject> g_blockCache;
static jobject blockStatic(const std::string& registryPath) {
  auto it = g_blockCache.find(registryPath);
  if (it != g_blockCache.end()) return it->second;
  std::string f;
  for (char c : registryPath) {
    if (c == ':' || c == '_' || c == '/') f += '_';
    else f += (char)std::toupper((unsigned char)c);
  }
  jobject blk = nullptr;
  if (C_Blk && !f.empty()) {
    jfieldID fid = sfld(C_Blk, f.c_str(), "Lnet/minecraft/class_2248;");
    if (fid) {
      jobject o = jvm::env->GetStaticObjectField(C_Blk, fid);
      clearEx();
      if (o) {
        blk = jvm::env->NewGlobalRef(o);
        jvm::env->DeleteLocalRef(o);
      }
    }
  }
  g_blockCache[registryPath] = blk; // nullptr for unknown names (cached negative)
  return blk;
}

// Press a movement/interaction KeyMapping by GLFW key code (used by modules + menu).
void setKeybindDown(const char* owner, int key, bool down) {
  (void)owner;
  JNIEnv* e = jvm::env;
  jobject opt = options();
  if (!opt) return;
  struct Map { int glfwKey; jfieldID* f; };
  static std::vector<Map> maps;
  if (maps.empty()) {
    maps = {
      {340 /*GLFW_LEFT_SHIFT*/, &F_Opt_keyShift}, {32 /*GLFW_SPACE*/, &F_Opt_keyJump},
      {87 /*W*/, &F_Opt_keyUp}, {65 /*A*/, &F_Opt_keyLeft}, {83 /*S*/, &F_Opt_keyDown}, {68 /*D*/, &F_Opt_keyRight},
      {69 /*E*/, &F_Opt_keyInventory}, {84 /*T*/, &F_Opt_keyChat}, {341 /*GLFW_LEFT_CONTROL*/, &F_Opt_keySprint},
      {8 /*K_MOUSE_LEFT*/, &F_Opt_keyAttack}, {9 /*K_MOUSE_RIGHT*/, &F_Opt_keyUse},
    };
  }
  for (auto& mp : maps) {
    if (mp.glfwKey == key && *mp.f) {
      jobject km = e->GetObjectField(opt, *mp.f);
      if (km) e->CallVoidMethod(km, M_Key_setDown, (jboolean)down);
      clearEx();
      return;
    }
  }
}

// Release/grab the game cursor (menu open/close). Runs on the render thread.
void setMouseGrabbed(bool grabbed) {
  JNIEnv* e = jvm::env;
  jobject m = mc();
  if (!m) return;
  if (grabbed) {
    // Minecraft already owns the cursor on its title, pause, and inventory
    // screens. Its grab method also dismisses the active screen.
    jobject screen = e->GetObjectField(m, F_Mc_screen);
    if (screen) {
      e->DeleteLocalRef(screen);
      return;
    }
    jobject localPlayer = e->GetObjectField(m, F_Mc_player);
    if (!localPlayer) return;
    e->DeleteLocalRef(localPlayer);
  }
  jobject mh = e->GetObjectField(m, F_Mc_mouseHandler);
  clearEx();
  if (!mh) return;
  if (grabbed) e->CallVoidMethod(mh, M_Mh_grabMouse);
  else         e->CallVoidMethod(mh, M_Mh_releaseMouse);
  clearEx();
  e->DeleteLocalRef(mh);
}

// FakeLag: stop the integrated server from reading our packets (netty autoRead).
void pauseServerReads(bool pause) {
  JNIEnv* e = jvm::env;
  jobject srv = server();
  if (!srv) return;
  jobject scl = e->GetObjectField(srv, F_Ms_connection);
  clearEx();
  if (!scl) return;
  jobject conns = e->CallObjectMethod(scl, M_Scl_getConnections);
  clearEx();
  if (!conns) { e->DeleteLocalRef(scl); return; }
  int n = listSize(conns); clearEx();
  if (n > 0) {
    jobject conn = listGet(conns, 0); clearEx();
    if (conn) {
      jobject channel = e->GetObjectField(conn, F_Conn_channel);
      if (channel) {
        // netty 4.2: Channel.setAutoRead moved to ChannelConfig
        jobject cfg = e->CallObjectMethod(channel, M_Netty_channel_config);
        clearEx();
        if (cfg) {
          e->CallObjectMethod(cfg, M_Netty_setAutoRead, (jboolean)!pause);
          clearEx();
          e->DeleteLocalRef(cfg);
        }
        e->DeleteLocalRef(channel);
      }
      e->DeleteLocalRef(conn);
    }
  }
  e->DeleteLocalRef(conns);
  e->DeleteLocalRef(scl);
}

// ---------------------------------------------------------------- friends persistence
// (FriendList itself lives in core/friends.h, implemented in client.cpp)

} // namespace grinch::mc

// ---------------------------------------------------------------- InternalGame
namespace grinch {

using grinch::mc::C_Atr; using grinch::mc::C_Bhr; using grinch::mc::C_Bp; using grinch::mc::C_Ck; using grinch::mc::C_Dir;
using grinch::mc::C_Rp; using grinch::mc::C_Inp; using grinch::mc::C_Gm2; using grinch::mc::C_Ih; using grinch::mc::C_V3; using grinch::mc::C_Mc; using grinch::mc::C_Acs;
using grinch::mc::C_Acm; using grinch::mc::C_Pl; using grinch::mc::C_Cv; using grinch::mc::C_Tmv;
using grinch::mc::C_Double; using grinch::mc::CT_Double;
namespace F = grinch::mc;
namespace MM = ::mc;

jobject InternalGame::missHit() {
  JNIEnv* e = jvm::env;
  if (!missHit_) {
    jfieldID up = e->GetStaticFieldID(C_Dir, MM::Dir::sf_UP, MM::Dir::sfd_UP);
    jobject dir = up ? e->GetStaticObjectField(C_Dir, up) : nullptr;
    jobject vec = e->NewObject(C_V3, F::CT_V3, (jdouble)0, (jdouble)0, (jdouble)0);
    jobject bp = e->NewObject(C_Bp, F::CT_Bp, (jint)0, (jint)0, (jint)0);
    jobject miss = dir && vec && bp ? e->CallStaticObjectMethod(C_Bhr, F::SM_Bhr_miss, vec, dir, bp) : nullptr;
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (miss) missHit_ = e->NewGlobalRef(miss);
  }
  return missHit_;
}
// Minecraft.handleKeybinds: no clicks behind a screen or while using an item
bool InternalGame::canClick() {
  JNIEnv* e = jvm::env;
  jobject m = mc::mc(), pl = mc::player();
  return m && pl && !e->GetObjectField(m, F::F_Mc_screen) && !F::callBool(pl, F::M_Liv_isUsingItem);
}
// Every GRINCH click is the game's own, what the mouse button runs: Minecraft.startAttack or
// startUseItem. It swings, sends and costs what it does in the game's code, not here.
// aim stands in for the crosshair's hit result during that one call.
void InternalGame::gameClick(bool left, jobject aim) {
  if (!canClick()) return;
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  jobject crosshair = e->GetObjectField(m, F::F_Mc_hitResult);
  if (aim) e->SetObjectField(m, F::F_Mc_hitResult, aim);
  if (left) {
    e->SetIntField(m, F::F_Mc_missTime, 0); // a miss holds clicks back until the button is let go: this is a new press
    e->CallBooleanMethod(m, F::M_Mc_startAttack);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (fcCam_) e->SetIntField(m, F::F_Mc_missTime, 10000); // the detached entity cannot interact
  } else {
    e->CallVoidMethod(m, F::M_Mc_startUseItem);
    if (e->ExceptionCheck()) e->ExceptionClear();
  }
  if (aim) e->SetObjectField(m, F::F_Mc_hitResult, crosshair);
}
void InternalGame::attack(uint64_t handle) {
  JNIEnv* e = jvm::env;
  jobject ent = mc::handleEntity(handle);
  jobject pl = mc::player();
  jobject m = mc::mc();
  if (!ent || !pl || !m) return;
  if (e->IsSameObject(ent, pl) || !F::isAttackable(ent)) return; // would get us kicked
  // already under the crosshair: the game's own result, with its real hit point
  jobject hr = e->GetObjectField(m, F::F_Mc_hitResult);
  if (hr && e->IsInstanceOf(hr, F::C_Ehr)) {
    jobject cur = e->CallObjectMethod(hr, F::M_Ehr_getEntity);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (cur && e->IsSameObject(cur, ent)) { gameClick(true, nullptr); return; }
  }
  jobject aim = e->NewObject(F::C_Ehr, F::CT_Ehr, ent);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (aim) gameClick(true, aim);
}
void InternalGame::swapAttack(uint64_t handle, int slot, bool swapBack) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  jobject gm = mc::gameMode();
  if (!pl || !gm || !canClick()) return;
  jobject inv = e->CallObjectMethod(pl, F::M_Pl_getInventory);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!inv) return;
  jint prev = e->CallIntMethod(inv, F::M_Inv_getSelectedSlot);
  if (e->ExceptionCheck()) e->ExceptionClear();
  e->CallVoidMethod(inv, F::M_Inv_setSelectedSlot, (jint)slot);
  if (e->ExceptionCheck()) e->ExceptionClear();
  attack(handle); // syncs the slot, then sends the attack
  if (!swapBack) return;
  e->CallVoidMethod(inv, F::M_Inv_setSelectedSlot, prev);
  if (e->ExceptionCheck()) e->ExceptionClear();
  e->CallVoidMethod(gm, F::M_Gm_ensureHasSentCarriedItem); // back before the next client tick
  if (e->ExceptionCheck()) e->ExceptionClear();
}
void InternalGame::piercingAttack() { // a left click with a PiercingWeapon in hand
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl || !F::M_Dcg_get || !F::SF_Dcs_piercing) return;
  jobject st = e->CallObjectMethod(pl, F::M_Liv_getMainHandItem);
  jobject type = e->GetStaticObjectField(F::C_Dcs, F::SF_Dcs_piercing);
  jobject comp = st && type ? e->CallObjectMethod(st, F::M_Dcg_get, type) : nullptr;
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (comp) gameClick(true, nullptr);
}
void InternalGame::leftClick() { // only attack() hits an entity: who gets hit is for the modules to decide
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  if (!m || fcCam_) return;
  jobject hr = e->GetObjectField(m, F::F_Mc_hitResult);
  if (!hr || !e->IsInstanceOf(hr, F::C_Ehr)) gameClick(true, nullptr);
  else if (missHit()) gameClick(true, missHit());
}
void InternalGame::useItem() { gameClick(false, nullptr); }
void InternalGame::useItemOn(Vec3 hit, Vec3 blockPos, int dir) {
  JNIEnv* e = jvm::env;
  static jfieldID dirFields[6] = {};
  if (!dirFields[0]) {
    dirFields[0] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_DOWN, MM::Dir::sfd_DOWN);
    dirFields[1] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_UP, MM::Dir::sfd_UP);
    dirFields[2] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_NORTH, MM::Dir::sfd_NORTH);
    dirFields[3] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_SOUTH, MM::Dir::sfd_SOUTH);
    dirFields[4] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_WEST, MM::Dir::sfd_WEST);
    dirFields[5] = e->GetStaticFieldID(C_Dir, MM::Dir::sf_EAST, MM::Dir::sfd_EAST);
    if (e->ExceptionCheck()) e->ExceptionClear();
  }
  if (dir < 0 || dir > 5 || !dirFields[dir]) return;
  jobject direction = e->GetStaticObjectField(C_Dir, dirFields[dir]);
  jobject vec = e->NewObject(C_V3, F::CT_V3, (jdouble)hit.x, (jdouble)hit.y, (jdouble)hit.z);
  jobject bp = e->NewObject(C_Bp, F::CT_Bp,
                           (jint)(int)std::floor(blockPos.x), (jint)(int)std::floor(blockPos.y), (jint)(int)std::floor(blockPos.z));
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!direction || !vec || !bp) return;
  jobject bhr = e->NewObject(C_Bhr, F::CT_Bhr, vec, direction, bp, (jboolean)false);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (bhr) gameClick(false, bhr);
}
void InternalGame::setRotation(float yaw, float pitch, bool instant) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl) return;
  e->SetFloatField(pl, F::F_Ent_yRot, yaw);
  e->SetFloatField(pl, F::F_Ent_xRot, pitch);
  if (instant) {
    e->SetFloatField(pl, F::F_Ent_yRotO, yaw);
    e->SetFloatField(pl, F::F_Ent_xRotO, pitch);
  }
}
void InternalGame::silentBegin(float yaw, float pitch) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl) return;
  if (!silentSaved_) { // keep the first (real) rotation across nested begins
    sYaw_ = e->GetFloatField(pl, F::F_Ent_yRot);
    sPitch_ = e->GetFloatField(pl, F::F_Ent_xRot);
    sYawO_ = e->GetFloatField(pl, F::F_Ent_yRotO);
    sPitchO_ = e->GetFloatField(pl, F::F_Ent_xRotO);
    silentSaved_ = true;
  }
  setRotation(yaw, pitch, true);
}
void InternalGame::silentEnd() {
  if (!silentSaved_) return;
  silentSaved_ = false;
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl) return;
  e->SetFloatField(pl, F::F_Ent_yRot, sYaw_);
  e->SetFloatField(pl, F::F_Ent_xRot, sPitch_);
  e->SetFloatField(pl, F::F_Ent_yRotO, sYawO_);
  e->SetFloatField(pl, F::F_Ent_xRotO, sPitchO_);
}
void InternalGame::setKey(int key, bool down) { mc::setKeybindDown("game", key, down); }
void InternalGame::jump() { pressJump(); }
void InternalGame::setSprint(bool on) {
  jobject pl = mc::player();
  if (!pl) return;
  jvm::env->CallVoidMethod(pl, F::M_Ent_setSprinting, (jboolean)on);
  if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
}
void InternalGame::dropHeld(bool all) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl) return;
  jobject inv = e->CallObjectMethod(pl, F::M_Pl_getInventory);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!inv) return;
  jobject held = e->CallObjectMethod(inv, F::M_Inv_getSelectedItem);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (held) {
    e->CallObjectMethod(pl, F::M_Pl_drop, held, (jboolean)all);
    if (e->ExceptionCheck()) e->ExceptionClear();
  }
}
void InternalGame::clickSlot(int slotIdx, int button, const char* clickType) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player(), gm = mc::gameMode(), m = mc::mc();
  if (!pl || !gm || !m) return;
  jobject menu = nullptr;
  int containerId = 0;
  jobject scr = e->GetObjectField(m, F::F_Mc_screen);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (scr && e->IsInstanceOf(scr, C_Acs)) {
    menu = e->GetObjectField(scr, F::F_Acs_menu);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (menu) containerId = F::getInt(menu, F::F_Acm_containerId);
  } else {
    menu = e->GetObjectField(pl, F::F_Pl_inventoryMenu);
    if (e->ExceptionCheck()) e->ExceptionClear();
  }
  if (!menu) return;
  jobject type = nullptr;
  if (strcmp(clickType, "QUICK_MOVE") == 0) type = e->GetStaticObjectField(C_Ck, F::SF_Ck_QUICK_MOVE);
  else if (strcmp(clickType, "SWAP") == 0) type = e->GetStaticObjectField(C_Ck, F::SF_Ck_SWAP);
  else if (strcmp(clickType, "THROW") == 0) type = e->GetStaticObjectField(C_Ck, F::SF_Ck_THROW);
  else type = e->GetStaticObjectField(C_Ck, F::SF_Ck_PICKUP);
  if (!type) return;
  e->CallVoidMethod(gm, F::M_Gm_handleInventoryMouseClick,
                    (jint)containerId, (jint)slotIdx, (jint)button, type, pl);
  if (e->ExceptionCheck()) e->ExceptionClear();
}
void InternalGame::setHotbar(int idx) {
  jobject pl = mc::player();
  if (!pl) return;
  jobject inv = jvm::env->CallObjectMethod(pl, F::M_Pl_getInventory);
  if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
  if (!inv) return;
  jvm::env->CallVoidMethod(inv, F::M_Inv_setSelectedSlot, (jint)idx);
  if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
}
void InternalGame::closeScreen() {
  jobject m = mc::mc();
  if (!m) return;
  jvm::env->CallVoidMethod(m, F::M_Mc_setScreen, (jobject)nullptr);
  if (jvm::env->ExceptionCheck()) jvm::env->ExceptionClear();
}
void InternalGame::setTimer(float rate) {
  JNIEnv* e = jvm::env;
  jobject srv = mc::server();
  if (!srv) return;
  jobject trm = e->GetObjectField(srv, F::F_Ms_tickRateManager);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!trm) return;
  // rate is a multiplier (1.0 = normal); setTickRate wants ticks/second (20 = normal).
  e->CallVoidMethod(trm, F::M_Trm_setTickRate, (jfloat)(rate * 20.f));
  if (e->ExceptionCheck()) e->ExceptionClear();
}
void InternalGame::sendChat(const std::string& msg) {
  JNIEnv* e = jvm::env;
  jobject pl = mc::player();
  if (!pl) return;
  jobject conn = e->GetObjectField(pl, F::F_Lp_connection);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!conn) return;
  // a leading / is a command (what the chat screen does); sendChat would say it
  bool cmd = !msg.empty() && msg[0] == '/';
  jstring s = jvm::str(cmd ? msg.c_str() + 1 : msg.c_str());
  e->CallVoidMethod(conn, cmd ? F::M_Cpl_sendCommand : F::M_Cpl_sendChat, s);
  if (e->ExceptionCheck()) e->ExceptionClear();
}
bool InternalGame::blockAt(const Vec3& pos) { return mc::blockAtWorld(pos); }
void InternalGame::holdFakeLag(bool on) { mc::pauseServerReads(on); }

// ---- feature actions ----
void InternalGame::scaleVelocity(float fx, float fy, float fz) {
  JNIEnv* e = jvm::env;
  jobject p = mc::player();
  if (!p) return;
  jobject v = e->GetObjectField(p, F::F_Ent_deltaMovement);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!v) return;
  Vec3 d = mc::vec3(v);
  e->DeleteLocalRef(v);
  // setDeltaMovement(double,double,double) -- the Vec3 overload isn't bound
  e->CallVoidMethod(p, F::M_Ent_setDeltaMovement,
                   (jdouble)(d.x * fx), (jdouble)(d.y * fy), (jdouble)(d.z * fz));
  if (e->ExceptionCheck()) e->ExceptionClear();
}

bool InternalGame::seedFreecam(jobject m, jobject pl) {
  JNIEnv* e = jvm::env;
  jobject renderer = e->GetObjectField(m, F::F_Mc_gameRenderer);
  jobject camera = renderer ? e->GetObjectField(renderer, F::F_Gr_mainCamera) : nullptr;
  bool initialized = camera && e->GetBooleanField(camera, F::F_Cam_initialized);
  jobject pos = initialized ? e->GetObjectField(camera, F::F_Cam_position)
                             : e->CallObjectMethod(pl, F::M_Ent_getEyePosition, (jfloat)1.f);
  F::clearEx();
  if (!pos) return false;
  fcX_ = e->GetDoubleField(pos, F::F_V3_x);
  fcY_ = e->GetDoubleField(pos, F::F_V3_y);
  fcZ_ = e->GetDoubleField(pos, F::F_V3_z);
  fcYaw_ = initialized ? e->GetFloatField(camera, F::F_Cam_yRot) : e->GetFloatField(pl, F::F_Ent_yRot);
  fcPitch_ = initialized ? e->GetFloatField(camera, F::F_Cam_xRot) : e->GetFloatField(pl, F::F_Ent_xRot);
  fcLastUs_ = nowUs();
  return true;
}

void InternalGame::moveFreecam(jobject m, jobject opt, float speed, float vertical) {
  JNIEnv* e = jvm::env;
  const uint64_t now = nowUs();
  const double dt = std::min(0.1, (now - fcLastUs_) / 1e6);
  fcLastUs_ = now;
  if (!opt || e->GetObjectField(m, F::F_Mc_screen) || client().gameplayPaused()) return;

  auto key = [&](jfieldID field) { return F::callBool(e->GetObjectField(opt, field), F::M_Key_isDown) ? 1 : 0; };
  const int forward = key(F::F_Opt_keyUp) - key(F::F_Opt_keyDown);
  const int strafe = key(F::F_Opt_keyLeft) - key(F::F_Opt_keyRight);
  const int up = key(F::F_Opt_keyJump) - key(F::F_Opt_keyShift);
  const double step = 10.0 * dt * (key(F::F_Opt_keySprint) ? 1.8 : 1.0);
  const double horizontal = std::hypot(forward, strafe);
  if (horizontal > 0) {
    const double yaw = fcYaw_ * 3.141592653589793 / 180.0;
    const double sin = std::sin(yaw), cos = std::cos(yaw);
    fcX_ += (-sin * forward + cos * strafe) * step * speed / horizontal;
    fcZ_ += ( cos * forward + sin * strafe) * step * speed / horizontal;
  }
  fcY_ += up * step * vertical;
}

#ifdef GRINCH_FABRIC_STARTUP
bool InternalGame::freecamWorldMatches(jobject m) {
  JNIEnv* e = jvm::env;
  return fcPlayer_ && fcLevel_ && m &&
         e->IsSameObject(e->GetObjectField(m, F::F_Mc_player), fcPlayer_) &&
         e->IsSameObject(e->GetObjectField(m, F::F_Mc_level), fcLevel_) &&
         e->IsSameObject(e->GetObjectField(m, F::F_Mc_cameraEntity), fcPlayer_);
}

bool InternalGame::freezeFreecamBody(bool freeze) {
  if (freeze == (fcBlankInput_ != nullptr)) return true;
  JNIEnv* e = jvm::env;
  jobject currentInput = e->GetObjectField(fcPlayer_, F::F_Lp_input);
  if (!freeze) {
    if (e->IsSameObject(currentInput, fcBlankInput_))
      e->SetObjectField(fcPlayer_, F::F_Lp_input, fcInput_);
    e->DeleteGlobalRef(fcInput_);
    e->DeleteGlobalRef(fcBlankInput_);
    fcInput_ = fcBlankInput_ = nullptr;
    return true;
  }

  jobject blank = e->NewObject(C_Inp, F::CT_Inp);
  F::clearEx();
  if (!blank || !currentInput) return false;
  fcBlankInput_ = e->NewGlobalRef(blank);
  if (fcBlankInput_) fcInput_ = e->NewGlobalRef(currentInput);
  F::clearEx();
  if (!fcInput_) {
    if (fcBlankInput_) e->DeleteGlobalRef(fcBlankInput_);
    fcBlankInput_ = nullptr;
    return false;
  }
  e->SetObjectField(fcPlayer_, F::F_Lp_input, blank);
  return true;
}

void InternalGame::freecamLeave() {
  JNIEnv* e = jvm::env;
  freezeFreecamBody(false);
  jobject opts = mc::options();
  if (opts && fcPerspective_) {
    e->CallVoidMethod(opts, F::M_Opt_setCameraType, fcPerspective_);
    F::clearEx();
  }
  for (jobject* ref : { &fcPlayer_, &fcLevel_, &fcPerspective_ }) {
    if (*ref) e->DeleteGlobalRef(*ref);
    *ref = nullptr;
  }
}

bool InternalGame::setFreecam(bool on, float speed, float vertical, bool freezeBody) {
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  if (fcPlayer_ && (!on || !freecamWorldMatches(m))) {
    freecamLeave();
    return false;
  }
  if (!on || !m) return false;

  if (!fcPlayer_) {
    jobject pl = e->GetObjectField(m, F::F_Mc_player);
    jobject lv = e->GetObjectField(m, F::F_Mc_level);
    jobject opt = e->GetObjectField(m, F::F_Mc_options);
    if (!pl || !lv || !opt || !e->IsSameObject(e->GetObjectField(m, F::F_Mc_cameraEntity), pl)) return false;
    jobject perspective = F::callObj(opt, F::M_Opt_getCameraType);
    if (!perspective || !seedFreecam(m, pl)) return false;
    fcPlayer_ = e->NewGlobalRef(pl);
    if (fcPlayer_) fcLevel_ = e->NewGlobalRef(lv);
    if (fcLevel_) fcPerspective_ = e->NewGlobalRef(perspective);
    F::clearEx();
    if (!fcPerspective_) {
      freecamLeave();
      return false;
    }
    jobject thirdPerson = e->GetStaticObjectField(F::C_Ct, F::SF_Ct_THIRD_PERSON_BACK);
    e->CallVoidMethod(opt, F::M_Opt_setCameraType, thirdPerson);
    F::clearEx();
  }
  if (!freezeFreecamBody(freezeBody)) {
    freecamLeave();
    return false;
  }
  fcSpeed_ = speed;
  fcVertical_ = vertical;
  return true;
}

void InternalGame::updateFreecamCamera(jobject camera) {
  if (!fcPlayer_) return;
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  if (!freecamWorldMatches(m)) return;
  jobject opt = e->GetObjectField(m, F::F_Mc_options);
  jobject view = F::callObj(opt, F::M_Opt_getCameraType);
  jobject firstPerson = e->GetStaticObjectField(F::C_Ct, F::SF_Ct_FIRST_PERSON);
  if (view && e->IsSameObject(view, firstPerson)) {
    jobject thirdPerson = e->GetStaticObjectField(F::C_Ct, F::SF_Ct_THIRD_PERSON_BACK);
    e->CallVoidMethod(opt, F::M_Opt_setCameraType, thirdPerson);
    F::clearEx();
  }
  moveFreecam(m, opt, fcSpeed_, fcVertical_);
  e->SetBooleanField(camera, F::F_Cam_detached, JNI_TRUE);
  e->CallVoidMethod(camera, F::M_Cam_setRotation, fcYaw_, fcPitch_);
  F::clearEx();
  e->CallVoidMethod(camera, F::M_Cam_setPosition, fcX_, fcY_, fcZ_);
  F::clearEx();
}

bool InternalGame::turnFreecam(jobject entity, double dx, double dy) {
  JNIEnv* e = jvm::env;
  if (!fcPlayer_ || !e->IsSameObject(entity, fcPlayer_)) return false;
  jobject m = mc::mc();
  if (!freecamWorldMatches(m)) return false;
  if (!e->GetObjectField(m, F::F_Mc_screen) && !client().gameplayPaused()) {
    fcYaw_ = wrapDegrees(fcYaw_ + static_cast<float>(dx * 0.15));
    fcPitch_ = std::clamp(fcPitch_ + static_cast<float>(dy * 0.15), -90.f, 90.f);
  }
  return true;
}
#else
// Desktop Freecam leaves the body through the game's own camera entity (what
// spectating uses): a stand-in player, never added to the world, moved here every
// frame. LocalPlayer then ignores its input and stops sending movement, so the body
// gets an empty input (held keys must not reach the server) and its movement packets
// go out from here, once per tick: the server sees a player standing where you left
// it, falling and taking knockback as usual. Runs at the end of the frame, so mouse
// movement (which lands on the body's rotation) is moved to the camera before the
// next ticks. Same as Agent.fcStep.
bool InternalGame::freecamEnter(jobject m, jobject pl, jobject lv) {
  JNIEnv* e = jvm::env;
  jobject opt = e->GetObjectField(m, F::F_Mc_options);
  jobject perspective = F::callObj(opt, F::M_Opt_getCameraType);
  if (!perspective || !seedFreecam(m, pl)) return false;
  jobject prof = F::callObj(pl, F::M_Pl_getGameProfile);
  jobject cam = prof ? e->NewObject(C_Rp, F::CT_Rp, lv, prof) : nullptr;
  F::clearEx();
  jobject input = e->NewObject(C_Inp, F::CT_Inp);
  F::clearEx();
  if (!cam || !input || !missHit()) {
    dlogf("freecam: setup failed");
    return false;
  }
  // the HUD reads the camera entity: your hotbar, armor and hunger, not the stand-in's
  e->SetObjectField(cam, F::F_Pl_inventory, e->GetObjectField(pl, F::F_Pl_inventory));
  e->SetObjectField(cam, F::F_Pl_foodData, e->GetObjectField(pl, F::F_Pl_foodData));
  e->SetObjectField(cam, F::F_Liv_attributes, e->GetObjectField(pl, F::F_Liv_attributes));
  e->SetObjectField(cam, F::F_Liv_equipment, e->GetObjectField(pl, F::F_Liv_equipment));
  fcY_ -= F::callFloat(cam, F::M_Ent_getEyeHeight);
  fcBodyYaw_ = e->GetFloatField(pl, F::F_Ent_yRot);
  fcBodyPitch_ = e->GetFloatField(pl, F::F_Ent_xRot);
  // Entity.turn clamps pitch at 90: a body looking straight down or up would eat the mouse
  fcPinPitch_ = std::max(-80.f, std::min(80.f, fcBodyPitch_));
  e->SetFloatField(pl, F::F_Ent_xRot, fcPinPitch_);
  e->SetFloatField(pl, F::F_Ent_xRotO, fcPinPitch_);
  fcInput_ = e->NewGlobalRef(e->GetObjectField(pl, F::F_Lp_input));
  e->SetObjectField(pl, F::F_Lp_input, input);
  // only a camera-controlling player refreshes these: a held W would keep walking the body
  e->SetFloatField(pl, F::F_Liv_xxa, 0.f);
  e->SetFloatField(pl, F::F_Liv_zza, 0.f);
  e->SetBooleanField(pl, F::F_Liv_jumping, JNI_FALSE);
  fcPlayer_ = e->NewGlobalRef(pl);
  fcLevel_ = e->NewGlobalRef(lv);
  fcCam_ = e->NewGlobalRef(cam);
  fcPerspective_ = e->NewGlobalRef(perspective);
  fcTick_ = e->GetIntField(pl, F::F_Ent_tickCount);
  jobject firstPerson = e->GetStaticObjectField(F::C_Ct, F::SF_Ct_FIRST_PERSON);
  e->CallVoidMethod(opt, F::M_Opt_setCameraType, firstPerson);
  F::clearEx();
  e->CallVoidMethod(m, F::M_Mc_setCameraEntity, cam);
  if (e->ExceptionCheck()) e->ExceptionClear();
  return true;
}

void InternalGame::freecamLeave() {
  JNIEnv* e = jvm::env;
  jobject m = mc::mc(), pl = mc::player();
  if (m) {
    jobject cur = e->GetObjectField(m, F::F_Mc_cameraEntity);
    if (pl && (!cur || e->IsSameObject(cur, fcCam_))) {
      e->CallVoidMethod(m, F::M_Mc_setCameraEntity, pl);
      F::clearEx();
    }
    e->SetIntField(m, F::F_Mc_missTime, 0);
  }
  if (fcPlayer_) {
    e->SetObjectField(fcPlayer_, F::F_Lp_input, fcInput_);
    e->SetFloatField(fcPlayer_, F::F_Ent_yRot, fcBodyYaw_);
    e->SetFloatField(fcPlayer_, F::F_Ent_yRotO, fcBodyYaw_);
    e->SetFloatField(fcPlayer_, F::F_Ent_xRot, fcBodyPitch_);
    e->SetFloatField(fcPlayer_, F::F_Ent_xRotO, fcBodyPitch_);
  }
  jobject opt = mc::options();
  if (opt && fcPerspective_) e->CallVoidMethod(opt, F::M_Opt_setCameraType, fcPerspective_);
  F::clearEx();
  for (jobject* r : { &fcCam_, &fcPlayer_, &fcLevel_, &fcInput_, &fcPerspective_ }) {
    if (*r) e->DeleteGlobalRef(*r);
    *r = nullptr;
  }
}

bool InternalGame::setFreecam(bool on, float speed, float vertical, bool /*freezeBody*/) {
  JNIEnv* e = jvm::env;
  jobject m = mc::mc(), pl = mc::player();
  jobject lv = m ? e->GetObjectField(m, F::F_Mc_level) : nullptr;
  if (fcCam_) {
    jobject cur = m ? e->GetObjectField(m, F::F_Mc_cameraEntity) : nullptr;
    if (!on || !pl || !lv || !e->IsSameObject(pl, fcPlayer_) || !e->IsSameObject(lv, fcLevel_) || !e->IsSameObject(cur, fcCam_)) {
      freecamLeave();
      return false;
    }
  }
  if (!on || !m || !pl || !lv) return false;
  if (!fcCam_ && !freecamEnter(m, pl, lv)) return false;

  if (!silentSaved_) { // a module's aimed action is not mouse movement
    fcYaw_ = wrapDegrees(fcYaw_ + e->GetFloatField(pl, F::F_Ent_yRot) - fcBodyYaw_);
    fcPitch_ = std::max(-90.f, std::min(90.f, fcPitch_ + e->GetFloatField(pl, F::F_Ent_xRot) - fcPinPitch_));
    e->SetFloatField(pl, F::F_Ent_yRot, fcBodyYaw_);
    e->SetFloatField(pl, F::F_Ent_yRotO, fcBodyYaw_);
    e->SetFloatField(pl, F::F_Ent_xRot, fcPinPitch_);
    e->SetFloatField(pl, F::F_Ent_xRotO, fcPinPitch_);
  }

  jobject opt = mc::options();
  moveFreecam(m, opt, speed, vertical);
  jobject pos = e->NewObject(C_V3, F::CT_V3, (jdouble)fcX_, (jdouble)fcY_, (jdouble)fcZ_);
  if (pos) { e->CallVoidMethod(fcCam_, F::M_Ent_setPos, pos); e->DeleteLocalRef(pos); }
  e->SetDoubleField(fcCam_, F::F_Ent_xo, fcX_);
  e->SetDoubleField(fcCam_, F::F_Ent_yo, fcY_);
  e->SetDoubleField(fcCam_, F::F_Ent_zo, fcZ_);
  e->SetDoubleField(fcCam_, F::F_Ent_xOld, fcX_);
  e->SetDoubleField(fcCam_, F::F_Ent_yOld, fcY_);
  e->SetDoubleField(fcCam_, F::F_Ent_zOld, fcZ_);
  e->SetFloatField(fcCam_, F::F_Ent_yRot, fcYaw_);
  e->SetFloatField(fcCam_, F::F_Ent_yRotO, fcYaw_);
  e->SetFloatField(fcCam_, F::F_Ent_xRot, fcPitch_);
  e->SetFloatField(fcCam_, F::F_Ent_xRotO, fcPitch_);

  // the HUD's hearts
  jfloat hp = e->CallFloatMethod(pl, F::M_Liv_getHealth);
  if (hp != e->CallFloatMethod(fcCam_, F::M_Liv_getHealth)) e->CallVoidMethod(fcCam_, F::M_Liv_setHealth, hp);
  jfloat abs = e->CallFloatMethod(pl, F::M_Liv_getAbsorptionAmount);
  if (abs != e->CallFloatMethod(fcCam_, F::M_Liv_getAbsorptionAmount)) e->CallVoidMethod(fcCam_, F::M_Liv_setAbsorptionAmount, abs);

  // the crosshair is picked from the camera, the hits would leave from the body:
  // no target for the next tick's clicks, and no left click at all
  e->SetObjectField(m, F::F_Mc_hitResult, missHit());
  e->SetObjectField(m, F::F_Mc_crosshairPickEntity, nullptr);
  e->SetIntField(m, F::F_Mc_missTime, 10000);

  int tick = e->GetIntField(pl, F::F_Ent_tickCount);
  if (tick != fcTick_) {
    fcTick_ = tick;
    if (!F::callBool(pl, F::M_Ent_isPassenger)) {
      e->SetFloatField(pl, F::F_Ent_xRot, fcBodyPitch_);
      e->SetObjectField(m, F::F_Mc_cameraEntity, pl);
      e->CallVoidMethod(pl, F::M_Lp_sendPosition);
      if (e->ExceptionCheck()) e->ExceptionClear();
      e->SetObjectField(m, F::F_Mc_cameraEntity, fcCam_);
      e->SetFloatField(pl, F::F_Ent_xRot, fcPinPitch_);
    }
  }
  if (e->ExceptionCheck()) e->ExceptionClear();
  return true;
}
#endif

// Applies the interaction-range base value to both the client player and the
// integrated-server player (the server validates reach itself).
void InternalGame::setReach(float blocks) {
  JNIEnv* e = jvm::env;
  struct Holder { jobject obj; bool local; };
  auto apply = [&](jobject living) {
    if (!living) return;
    jobject attrs = e->CallObjectMethod(living, F::M_Liv_getAttributes);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (!attrs) return;
    // getInstance takes the RegistryEntry object, not the field id
    jobject attr = e->GetStaticObjectField(F::C_Atr, F::SF_Atr_entityRange);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (attr) {
      jobject inst = e->CallObjectMethod(attrs, F::M_Amap_getInstance, attr);
      if (e->ExceptionCheck()) e->ExceptionClear();
      e->DeleteLocalRef(attr);
      if (inst) {
        e->CallVoidMethod(inst, F::M_Ainst_setBaseValue, (jdouble)blocks);
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(inst);
      }
    }
    e->DeleteLocalRef(attrs);
  };
  apply(mc::player());
  // server player via PlayerList.getPlayer(uuid)
  jobject srv = mc::server();
  if (srv) {
    jobject m = mc::mc();
    jobject pl = mc::player();
    if (m && pl) {
      jobject uuid = e->GetObjectField(pl, F::F_Ent_uuid);
      if (e->ExceptionCheck()) e->ExceptionClear();
      jobject plist = e->CallObjectMethod(srv, F::M_Ms_getPlayerList);
      if (e->ExceptionCheck()) e->ExceptionClear();
      if (plist && uuid) {
        jobject sp = e->CallObjectMethod(plist, F::M_Plst_getPlayer, uuid);
        if (e->ExceptionCheck()) e->ExceptionClear();
        apply(sp);
        if (sp) e->DeleteLocalRef(sp);
      }
      if (plist) e->DeleteLocalRef(plist);
      if (uuid) e->DeleteLocalRef(uuid);
    }
  }
}

// Hides vanilla name tags by keeping every player in a team with NEVER visibility.
// Vanilla name tags off, teams intact (a player's team is their color and who their
// teammates are, so nobody may be moved out of one). A real team's tags are turned off on
// the team, remembering its setting; only players with no team join our own team, and
// never us: we would then count as everyone's teammate. Repeated while hidden, so new
// players and server team updates are picked up. Same as Agent.setNametagsHidden.
void InternalGame::clearTagTeams() {
  JNIEnv* e = jvm::env;
  for (auto& t : tagTeams_) { e->DeleteGlobalRef(t.first); e->DeleteGlobalRef(t.second); }
  tagTeams_.clear();
}

void InternalGame::setNametagsVisible(bool visible) {
  JNIEnv* e = jvm::env;
  jobject lvl = mc::level();
  if (!lvl) return;
  jobject sb = e->CallObjectMethod(lvl, F::M_Lvl_getScoreboard);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!sb) return;
  if (!tagBoard_ || !e->IsSameObject(sb, tagBoard_)) { // a new world's scoreboard
    clearTagTeams();
    if (tagBoard_) e->DeleteGlobalRef(tagBoard_);
    tagBoard_ = e->NewGlobalRef(sb);
  }
  jstring tname = e->NewStringUTF("grinch_h");
  jobject own = e->CallObjectMethod(sb, F::M_Sb_getPlayerTeam, tname);
  if (e->ExceptionCheck()) e->ExceptionClear();

  if (visible) {
    for (auto& t : tagTeams_) e->CallVoidMethod(t.first, F::M_Pt_setNameTagVisibility, t.second);
    if (e->ExceptionCheck()) e->ExceptionClear();
    clearTagTeams();
    if (own) {
      // removing while iterating would throw: names first
      std::vector<jobject> names;
      jobject set = e->GetObjectField(own, F::F_Pt_players);
      jobject it = set ? e->CallObjectMethod(set, F::M_Iterable_iterator) : nullptr;
      if (e->ExceptionCheck()) e->ExceptionClear();
      while (it && e->CallBooleanMethod(it, F::M_Iterator_hasNext)) {
        jobject nm = e->CallObjectMethod(it, F::M_Iterator_next);
        if (e->ExceptionCheck()) { e->ExceptionClear(); break; }
        if (nm) names.push_back(nm);
      }
      for (jobject nm : names) {
        e->CallBooleanMethod(sb, F::M_Sb_removePlayerFromTeam, (jstring)nm);
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(nm);
      }
      if (it) e->DeleteLocalRef(it);
      if (set) e->DeleteLocalRef(set);
      e->DeleteLocalRef(own);
    }
    e->DeleteLocalRef(tname);
    e->DeleteLocalRef(sb);
    return;
  }

  if (!own) {
    own = e->CallObjectMethod(sb, F::M_Sb_addPlayerTeam, tname);
    if (e->ExceptionCheck()) e->ExceptionClear();
  }
  // setNameTagVisibility takes the Team$Visibility enum object, not the field id
  jobject never = e->GetStaticObjectField(F::C_Tmv, F::SF_Tmv_NEVER);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!own || !never) {
    if (own) e->DeleteLocalRef(own);
    if (never) e->DeleteLocalRef(never);
    e->DeleteLocalRef(tname);
    e->DeleteLocalRef(sb);
    return;
  }
  e->CallVoidMethod(own, F::M_Pt_setNameTagVisibility, never);
  if (e->ExceptionCheck()) e->ExceptionClear();
  jobject self = mc::player();
  jobject players = e->GetObjectField(lvl, F::F_Cl_players);
  if (e->ExceptionCheck()) e->ExceptionClear();
  int n = players ? mc::listSize(players) : 0;
  for (int i = 0; i < n && i < 256; i++) {
    jobject pl = mc::listGet(players, i);
    if (e->ExceptionCheck()) { e->ExceptionClear(); continue; }
    if (!pl) continue;
    if (e->IsSameObject(pl, self)) { e->DeleteLocalRef(pl); continue; }
    jobject prof = e->CallObjectMethod(pl, F::M_Pl_getGameProfile);
    if (e->ExceptionCheck()) { e->ExceptionClear(); e->DeleteLocalRef(pl); continue; }
    jobject jname = prof ? e->CallObjectMethod(prof, F::M_GameProfile_getName) : nullptr;
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (jname) {
      jobject team = e->CallObjectMethod(sb, F::M_Sb_getPlayersTeam, (jstring)jname);
      if (e->ExceptionCheck()) e->ExceptionClear();
      if (!team) {
        // (String, PlayerTeam) -- the team object, not its name
        e->CallBooleanMethod(sb, F::M_Sb_addPlayerToTeam, (jstring)jname, own);
        if (e->ExceptionCheck()) e->ExceptionClear();
      } else {
        if (!e->IsSameObject(team, own)) {
          jobject vis = e->CallObjectMethod(team, F::M_Tm_getNameTagVisibility);
          if (e->ExceptionCheck()) e->ExceptionClear();
          if (vis && !e->IsSameObject(vis, never)) {
            bool known = false;
            for (auto& t : tagTeams_)
              if (e->IsSameObject(t.first, team)) { // the server changed it since: that is its setting now
                e->DeleteGlobalRef(t.second);
                t.second = e->NewGlobalRef(vis);
                known = true;
              }
            if (!known) tagTeams_.push_back({ e->NewGlobalRef(team), e->NewGlobalRef(vis) });
            e->CallVoidMethod(team, F::M_Pt_setNameTagVisibility, never);
            if (e->ExceptionCheck()) e->ExceptionClear();
          }
          if (vis) e->DeleteLocalRef(vis);
        }
        e->DeleteLocalRef(team);
      }
      e->DeleteLocalRef(jname);
    }
    if (prof) e->DeleteLocalRef(prof);
    e->DeleteLocalRef(pl);
  }
  if (players) e->DeleteLocalRef(players);
  e->DeleteLocalRef(never);
  e->DeleteLocalRef(own);
  e->DeleteLocalRef(tname);
  e->DeleteLocalRef(sb);
}

void InternalGame::setChatVisible(bool visible) {
  JNIEnv* e = jvm::env;
  jobject opt = mc::options();
  if (!opt) return;
  jobject oi = e->GetObjectField(opt, F::F_Opt_chatVisibility);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!oi) return;
  // OptionInstance.set takes the enum value object, not the field id
  jobject v = e->GetStaticObjectField(F::C_Cv, visible ? F::SF_Cv_FULL : F::SF_Cv_HIDDEN);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (v) {
    e->CallVoidMethod(oi, F::M_Oi_set, v);
    if (e->ExceptionCheck()) e->ExceptionClear();
    e->DeleteLocalRef(v);
  }
  e->DeleteLocalRef(oi);
}

void InternalGame::setRightClickDelay(int ticks) {
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  if (!m) return;
  e->SetIntField(m, F::F_Mc_rightClickDelay, (jint)ticks);
}

void InternalGame::setNoJumpDelay(int ticks) {
  JNIEnv* e = jvm::env;
  jobject living = mc::player();
  if (!living) return;
  e->SetIntField(living, F::F_Liv_noJumpDelay, (jint)ticks);
}

void InternalGame::setGamma(float gamma) {
  JNIEnv* e = jvm::env;
  jobject opt = mc::options();
  if (!opt) return;
  jobject oi = e->GetObjectField(opt, F::F_Opt_gamma);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!oi) return;
  jobject boxed = e->NewObject(C_Double, CT_Double, (jdouble)gamma);
  if (boxed) {
    // straight into the value field: set() rejects anything outside 0..1
    e->SetObjectField(oi, F::F_Oi_value, boxed);
    if (e->ExceptionCheck()) e->ExceptionClear();
    e->DeleteLocalRef(boxed);
  }
  e->DeleteLocalRef(oi);
}

void InternalGame::setGraphicsFast(bool fast) {
  JNIEnv* e = jvm::env;
  jobject opt = mc::options();
  if (!opt) return;
  jobject oi = e->GetObjectField(opt, F::F_Opt_graphicsPreset);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!oi) return;
  // OptionInstance.set takes the GraphicsMode value object, not the field id
  jobject g = e->GetStaticObjectField(F::C_Gpr, fast ? F::SF_Gpr_FAST : F::SF_Gpr_FANCY);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (g) {
    e->CallVoidMethod(oi, F::M_Oi_set, g);
    if (e->ExceptionCheck()) e->ExceptionClear();
    e->DeleteLocalRef(g);
  }
  e->DeleteLocalRef(oi);
}

void InternalGame::setHideGui(bool hide) {
  JNIEnv* e = jvm::env;
  jobject opt = mc::options();
  if (!opt) return;
  e->SetBooleanField(opt, F::F_Opt_hideGui, (jboolean)hide);
  if (e->ExceptionCheck()) e->ExceptionClear();
}

void InternalGame::setWeather(float rain, float thunder) {
  JNIEnv* e = jvm::env;
  jobject lv = mc::level();
  if (!lv) return;
  e->SetFloatField(lv, F::F_Cl_rainLevel, (jfloat)rain);
  e->SetFloatField(lv, F::F_Cl_thunderLevel, (jfloat)thunder);
  if (e->ExceptionCheck()) e->ExceptionClear();
}

int InternalGame::destroyStage() {
  jobject gm = mc::gameMode();
  if (!gm) return -1;
  // The game's own getDestroyStage(): progress>0 ? (int)(progress*10) : -1 (progress is a 0..1 float).
  float p = F::getFloat(gm, F::F_Gm_destroyProgress);
  return p > 0.f ? (int)(p * 10.f) : -1;
}

uint64_t InternalGame::crosshairEntity() {
  if (fcCam_) return 0; // picked from the flying camera, hits would leave from the body
  JNIEnv* e = jvm::env;
  jobject m = mc::mc();
  if (!m) return 0;
  jobject ent = e->GetObjectField(m, F::F_Mc_crosshairPickEntity);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!ent) return 0;
  uint64_t h = mc::handleFor(ent, nullptr);
  e->DeleteLocalRef(ent);
  return h;
}

int InternalGame::blockIndexAt(const Vec3& pos, const std::vector<std::string>& names) {
  JNIEnv* e = jvm::env;
  jobject state = F::blockStateObj(pos);
  if (!state) return -2;
  int out = -1;
  if (!F::callBool(state, F::M_Bsb_isAir)) {
    jobject block = e->CallObjectMethod(state, F::M_Bsb_getBlock);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (block) {
      for (size_t i = 0; i < names.size(); i++) {
        jobject target = F::blockStatic(names[i]);
        if (target && e->IsSameObject(block, target)) { out = (int)i; break; }
      }
      e->DeleteLocalRef(block);
    }
  }
  e->DeleteLocalRef(state);
  return out;
}

std::string InternalGame::blockNameAt(const Vec3& pos) {
  JNIEnv* e = jvm::env;
  jobject state = F::blockStateObj(pos);
  if (!state) return {};
  std::string out;
  if (!F::callBool(state, F::M_Bsb_isAir)) {
    jobject block = e->CallObjectMethod(state, F::M_Bsb_getBlock);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (block) {
      jobject reg = e->GetStaticObjectField(F::C_Reg, F::SF_Reg_BLOCK);
      if (reg) {
        jobject id = e->CallObjectMethod(reg, F::M_Rgy_getKey, block);
        if (e->ExceptionCheck()) e->ExceptionClear();
        if (id) {
          jstring s = (jstring)e->CallObjectMethod(id, F::M_Rl_toShortString);
          if (e->ExceptionCheck()) e->ExceptionClear();
          out = jvm::toStr(s);
          e->DeleteLocalRef(id);
        }
        e->DeleteLocalRef(reg);
      }
      e->DeleteLocalRef(block);
    }
  }
  e->DeleteLocalRef(state);
  return out;
}

int InternalGame::anchorChargeAt(const Vec3& pos) {
  JNIEnv* e = jvm::env;
  jobject state = F::blockStateObj(pos);
  if (!state) return -1;
  int out = -1;
  if (!F::callBool(state, F::M_Bsb_isAir)) {
    // state.get(BlockStateProperties.RESPAWN_ANCHOR_CHARGES) -> boxed Integer
    jobject prop = e->GetStaticObjectField(F::C_Props, F::SF_Props_CHARGES);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (prop) {
      jobject boxed = e->CallObjectMethod(state, F::M_Bsb_getProp, prop);
      if (e->ExceptionCheck()) e->ExceptionClear();
      if (boxed) {
        out = e->CallIntMethod(boxed, F::M_Integer_intValue);
        if (e->ExceptionCheck()) { e->ExceptionClear(); out = -1; }
        e->DeleteLocalRef(boxed);
      }
      e->DeleteLocalRef(prop);
    }
  }
  e->DeleteLocalRef(state);
  return out;
}

void InternalGame::setAttackSpeed(float speed) {
  JNIEnv* e = jvm::env;
  auto apply = [&](jobject living) {
    if (!living) return;
    jobject attrs = e->CallObjectMethod(living, F::M_Liv_getAttributes);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (!attrs) return;
    // getInstance takes the RegistryEntry object, not the field id
    jobject attr = e->GetStaticObjectField(F::C_Atr, F::SF_Atr_attackSpeed);
    if (e->ExceptionCheck()) e->ExceptionClear();
    if (attr) {
      jobject inst = e->CallObjectMethod(attrs, F::M_Amap_getInstance, attr);
      if (e->ExceptionCheck()) e->ExceptionClear();
      e->DeleteLocalRef(attr);
      if (inst) {
        e->CallVoidMethod(inst, F::M_Ainst_setBaseValue, (jdouble)speed);
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(inst);
      }
    }
    e->DeleteLocalRef(attrs);
  };
  apply(mc::player());
}

void InternalGame::finishDestroy() {
  JNIEnv* e = jvm::env;
  jobject gm = mc::gameMode();
  if (!gm || !F::getBool(gm, F::F_Gm_isDestroying)) return;
  jobject pos = e->GetObjectField(gm, F::F_Gm_destroyBlockPos);
  if (e->ExceptionCheck()) e->ExceptionClear();
  if (!pos) return;
  e->CallBooleanMethod(gm, F::M_Gm_destroyBlock, pos);
  if (e->ExceptionCheck()) e->ExceptionClear();
  e->DeleteLocalRef(pos);
}

static std::mutex g_qMtx;
static std::vector<std::function<void()>> g_queue;
void InternalGame::executeOnGameThread(std::function<void()> fn) {
  std::lock_guard<std::mutex> lk(g_qMtx);
  g_queue.push_back(std::move(fn));
}
void runGameThreadQueue() {
  std::vector<std::function<void()>> q;
  {
    std::lock_guard<std::mutex> lk(g_qMtx);
    q.swap(g_queue);
  }
  for (auto& f : q) f();
}

} // namespace grinch
