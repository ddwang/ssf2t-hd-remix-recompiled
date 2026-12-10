// Move overlay tests: the label for each fighter state and the special-move names. Pure logic, no game files.
// Run: ssf2t_move_overlay_tests

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "updater/third_party/miniz/miniz.h"

#include "game_font.h"
#include "language_setting.h"
#include "localization/active_language.h"
#include "move_overlay.h"

using namespace ssf2t;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

constexpr int kRyu = character::kRyuGuestCharacter;
constexpr int kHonda = 1;
constexpr int kKen = character::kKenGuestCharacter;

FighterAction Action(uint8_t state, uint8_t step = 0) {
  FighterAction a;
  a.character = kRyu;
  a.state = state;
  a.step = step;
  return a;
}

FighterAction Normal(uint8_t stance, uint8_t button, uint8_t strength) {
  FighterAction a = Action(kStateNormal);
  a.stance = stance;
  a.button = button;
  a.strength = strength;
  return a;
}

FighterAction Special(int character, uint8_t move) {
  FighterAction a = Action(kStateSpecial);
  a.character = character;
  a.move = move;
  return a;
}

// A .rf table with 'A' and 'V' and the kerning pair A,V of -3, laid out like the game's fonts.
std::vector<uint8_t> TwoGlyphFont() {
  std::vector<uint8_t> rf(0x90 + 2 * 16 + 6, 0);
  rf[8] = 2;
  const uint8_t a[16] = {'A', 0, 10, 0, 20, 0, 0, 0, 34, 56, 0, 14, 33, 31, 0, 1};
  const uint8_t v[16] = {'V', 0, 50, 0, 20, 0, 0, 0, 32, 56, 0xFE, 14, 33, 31, 0, 0};
  std::copy(a, a + 16, rf.begin() + 0x90);
  std::copy(v, v + 16, rf.begin() + 0xA0);
  const uint8_t pair[6] = {'A', 0, 'V', 0, 0xFD, 0xFF};
  std::copy(pair, pair + 6, rf.begin() + 0xB0);
  return rf;
}

// A 2x1 SG28XT03 texture: a transparent white texel and an opaque grey one.
std::vector<uint8_t> TwoTexelTexture(const std::string& name) {
  std::vector<uint8_t> file = {'S', 'G', '2', '8', 'X', 'T', '0', '3'};
  file.resize(20, 0);
  file.insert(file.end(), name.begin(), name.end());
  file.push_back(0);
  file.resize((file.size() + 3) & ~size_t(3), 0);
  const uint8_t fields[13] = {2, 0, 0, 0, 0, 2, 0, 1, 0, 0, 0, 0, 1};
  file.insert(file.end(), fields, fields + 13);
  const uint8_t texels[4] = {0x0F, 0xFF, 0xF8, 0x88};
  file.insert(file.end(), texels, texels + 4);
  return file;
}

}  // namespace

// A 30GF archive: `count` index entries, the first one `key` at the data, which is `data` padded to `stored` bytes.
std::filesystem::path WriteArchive(const char* name, uint32_t count, uint32_t key, uint32_t stored, uint32_t length,
                                   std::vector<uint8_t> data) {
  std::vector<uint8_t> bytes(0x800 + size_t(count) * 16, 0);
  const auto put = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = uint8_t(v >> (8 * i));
  };
  bytes[0] = '3', bytes[1] = '0', bytes[2] = 'G', bytes[3] = 'F';
  put(4, count);
  put(0x800, key), put(0x804, uint32_t(bytes.size())), put(0x808, stored), put(0x80C, length);
  data.resize(stored);
  bytes.insert(bytes.end(), data.begin(), data.end());
  const auto path = std::filesystem::temp_directory_path() / name;
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  return path;
}

std::vector<uint8_t> Packed(const std::vector<uint8_t>& plain) {
  std::vector<uint8_t> packed(mz_compressBound(mz_ulong(plain.size())));
  mz_ulong size = mz_ulong(packed.size());
  CHECK(mz_compress(packed.data(), &size, plain.data(), mz_ulong(plain.size())) == MZ_OK);
  packed.resize(size);
  return packed;
}

// Entries are read back, and a damaged index cannot ask for more than any real entry needs: each archive past a bound
// below is otherwise well formed, so only the bound rejects it.
void TestArchiveReader() {
  const std::vector<uint8_t> plain(300, 'x');
  const std::vector<uint8_t> packed = Packed(plain);
  const uint32_t stored = uint32_t(packed.size());
  const uint32_t length = uint32_t(plain.size());
  constexpr uint32_t kOverBound = (16u << 20) + 1;
  const auto good = WriteArchive("ssf2t_overlay_good.fpg", 1, 7, stored, length, packed);
  CHECK(ReadArchiveEntry(good, 7) == plain);
  CHECK(ReadArchiveEntry(good, 8).empty());
  const auto many = WriteArchive("ssf2t_overlay_many.fpg", (1u << 16) + 1, 7, stored, length, packed);
  CHECK(ReadArchiveEntry(many, 7).empty());
  const auto padded = WriteArchive("ssf2t_overlay_padded.fpg", 1, 7, kOverBound, length, packed);
  CHECK(ReadArchiveEntry(padded, 7).empty());
  const std::vector<uint8_t> big(kOverBound, 0);
  const std::vector<uint8_t> big_packed = Packed(big);
  const auto large = WriteArchive("ssf2t_overlay_large.fpg", 1, 7, uint32_t(big_packed.size()), kOverBound, big_packed);
  CHECK(ReadArchiveEntry(large, 7).empty());
  for (const auto& path : {good, many, padded, large}) std::filesystem::remove(path);
}

int main() {
  TestArchiveReader();

  // The game font reader.
  const auto font = ParseGameFont(TwoGlyphFont());
  CHECK(font && font->glyphs.size() == 2);
  if (font) {
    const GameFont::Glyph& v = font->glyphs.at('V');
    CHECK(v.x == 50 && v.y == 20 && v.width == 33 && v.height == 31 && v.left == -2 && v.top == 14 && v.advance == 32);
    CHECK(GameTextWidth(*font, "AV") == 34 - 3 + 32);
    CHECK(GameTextWidth(*font, "A?V") == 34 - 3 + 32);  // a missing glyph is skipped
  }
  CHECK(!ParseGameFont(std::vector<uint8_t>(0x40, 0)));
  const auto texture = DecodeFontTexture(TwoTexelTexture("C:\\RF font\\HelveticaBold60-0"), "HelveticaBold60-0");
  CHECK(texture && texture->width == 2 && texture->height == 1);
  if (texture) {
    CHECK((texture->rgba == std::vector<uint8_t>{255, 255, 255, 0, 136, 136, 136, 255}));
  }
  CHECK(!DecodeFontTexture(TwoTexelTexture("OtherFont-0"), "HelveticaBold60-0"));

  CHECK(MoveLabel(Action(0)).empty());  // standing or walking
  CHECK(MoveLabel(Action(6)).empty());  // recovering or getting up
  CHECK(MoveLabel(Action(kStateCrouch)) == "Crouching");
  CHECK(MoveLabel(Action(kStateBlock)) == "Blocking");
  CHECK(MoveLabel(Action(kStateHit, kHitStunStep)) == "Hit");
  CHECK(MoveLabel(Action(kStateHit, 4)) == "Knocked down");
  CHECK(MoveLabel(Action(kStateJump)) == "Jumping");
  CHECK(MoveLabel(Action(99)).empty());

  FighterAction jump_attack = Normal(4, kKickButton, 4);
  jump_attack.state = kStateJump;
  jump_attack.step = kJumpAttackStep;
  CHECK(MoveLabel(jump_attack) == "Jumping HK");

  CHECK(MoveLabel(Normal(0, 0, 0)) == "Standing LP");
  CHECK(MoveLabel(Normal(0, 0, 2)) == "Standing MP");
  CHECK(MoveLabel(Normal(kCrouchStance, kKickButton, 0)) == "Crouching LK");
  CHECK(MoveLabel(Normal(kCrouchStance, 0, 4)) == "Crouching HP");

  // Ryu's HD Remix special ids, checked in the game.
  CHECK(MoveLabel(Special(kRyu, 0)) == "Hadoken");
  CHECK(MoveLabel(Special(kRyu, 2)) == "Hurricane Kick");
  CHECK(MoveLabel(Special(kRyu, 4)) == "Shoryuken");
  CHECK(MoveLabel(Special(kRyu, 6)) == "Red Hadoken");
  CHECK(MoveLabel(Special(kRyu, 8)) == "Super");
  // Ken's HD Remix special ids, checked in the game. The special kicks are qcf + LK, MK or HK.
  CHECK(MoveLabel(Special(kKen, 0)) == "Hadoken");
  CHECK(MoveLabel(Special(kKen, 2)) == "Hurricane Kick");
  CHECK(MoveLabel(Special(kKen, 4)) == "Shoryuken");
  CHECK(MoveLabel(Special(kKen, 6)) == "Super");
  CHECK(MoveLabel(Special(kKen, 8)) == "Special Kick 2");
  CHECK(MoveLabel(Special(kKen, 10)) == "Special Kick 1");
  CHECK(MoveLabel(Special(kKen, 12)) == "Special Kick 3");
  CHECK(MoveLabel(Special(kKen, 14)) == "Special");
  // Unknown ids and unmapped characters show "Special".
  CHECK(MoveLabel(Special(kRyu, 10)) == "Special");
  CHECK(MoveLabel(Special(kRyu, 3)) == "Special");
  CHECK(MoveLabel(Special(kRyu, 200)) == "Special");
  // The other characters' ids, checked in the game.
  CHECK(MoveLabel(Special(kHonda, 0)) == "Torpedo");
  CHECK(MoveLabel(Special(kHonda, 8)) == "Ochio Throw");
  CHECK(MoveLabel(Special(2, 12)) == "Back Hop");            // Blanka
  CHECK(MoveLabel(Special(3, 4)) == "Super");                // Guile
  CHECK(MoveLabel(Special(10, 12)) == "Alt Dashing Upper");  // Balrog
  CHECK(MoveLabel(Special(11, 12)) == "Flip Kick");          // Vega
  CHECK(MoveLabel(Special(15, 6)) == "Up Kick");             // Dee Jay
  CHECK(MoveLabel(Special(5, 0)) == "Spinning Bird Kick");    // Chun-Li
  CHECK(MoveLabel(Special(5, 6)) == "Up Kick");
  CHECK(MoveLabel(Special(online::kAkumaCharacter, 6)) == "Red Hadoken");
  CHECK(MoveLabel(Special(online::kAkumaCharacter, 8)) == "Teleport");

  // Variants the special id doesn't tell apart.
  FighterAction hadoken = Special(kRyu, 0);
  CHECK(MoveLabel(hadoken) == "Hadoken");
  hadoken.fake_hadoken = true;
  CHECK(MoveLabel(hadoken) == "Fake Hadoken");
  FighterAction shoryuken = Special(kRyu, 4);
  shoryuken.fake_hadoken = true;
  CHECK(MoveLabel(shoryuken) == "Shoryuken");
  FighterAction overhead = Special(kKen, 8);
  overhead.step = kSpecialFollowUpStep;
  CHECK(MoveLabel(overhead) == "Overhead Kick");
  FighterAction rekka = Special(14, 0);  // Fei Long
  CHECK(MoveLabel(rekka) == "Rekka Punch 1");
  rekka.step = kSpecialFollowUpStep;
  CHECK(MoveLabel(rekka) == "Rekka Punch 2");
  rekka.step = kRekkaThirdStep;
  CHECK(MoveLabel(rekka) == "Rekka Punch 3");
  FighterAction air_fireball = Special(online::kAkumaCharacter, 0);
  CHECK(MoveLabel(air_fireball) == "Hadoken");
  air_fireball.airborne = 1;
  CHECK(MoveLabel(air_fireball) == "Air Fireball");
  FighterAction drill = Normal(kAirStance, kKickButton, 4);
  drill.character = 7;  // Dhalsim
  CHECK(MoveLabel(drill) == "Drill");
  drill.button = 0;
  CHECK(MoveLabel(drill) == "Head-First Drill");
  FighterAction host = Special(kRyu, 14);
  host.host_move = character::HostMoveKind::kRagingDemon;
  CHECK(MoveLabel(host) == "Shun Goku Satsu");
  host.host_move = character::HostMoveKind::kInazuma;
  CHECK(MoveLabel(host) == "Inazuma Kick");
  // A host move the host has not cleared yet is not shown once the carrier leaves its special.
  host.state = kStateCrouch;
  CHECK(MoveLabel(host) == "Crouching");
  host.state = kStateHit;
  host.step = kHitStunStep;
  CHECK(MoveLabel(host) == "Hit");
  CHECK(SpecialName(-1, 0).empty());
  CHECK(SpecialName(online::kCharacterCount, 0).empty());

  // The game's fake mark is cleared at the release, so the tracker keeps what the windup showed until the move ends.
  {
    FakeHadokenTracker tracker;
    FighterAction windup = Special(kRyu, 0);
    windup.step = 2;
    FighterAction release = windup;
    release.step = kFireballStep;
    CHECK(!tracker.Update(release, false));  // first seen after the release
    CHECK(tracker.Update(windup, true));
    CHECK(tracker.Update(release, false));
    CHECK(tracker.Update(release, false));
    CHECK(!tracker.Update(windup, false));  // a real one straight after
    CHECK(!tracker.Update(release, false));
    CHECK(tracker.Update(windup, true));
    CHECK(!tracker.Update(Action(0), true));  // standing: the mark alone names nothing
    CHECK(!tracker.Update(release, false));
    FighterAction ken = Special(kKen, 0);
    CHECK(!tracker.Update(ken, true));
    CHECK(tracker.Update(windup, true));
    CHECK(!tracker.Update(Special(kRyu, 2), false));  // another special
  }

  // UTF-8 text walks by code point, so the font's Latin-1 glyphs are found.
  {
    const std::string_view text = "P\xC3\xA9\xE2\x80\x94";
    size_t at = 0;
    CHECK(NextCodePoint(text, at) == 'P');
    CHECK(NextCodePoint(text, at) == 0xE9);
    CHECK(NextCodePoint(text, at) == 0x2014 && at == text.size());
    const std::string_view broken = "\xC3" "A";
    at = 0;
    CHECK(NextCodePoint(broken, at) == 0xC3 && at == 1);
  }

  // In Portugues Brasil the words come from the UI table and the move names from the game's translated move list.
  localization::SetActiveLanguage(kPortugueseBrazilKey);
  CHECK(MoveLabel(Action(kStateCrouch)) == "Agachado");
  CHECK(MoveLabel(Normal(0, kKickButton, 2)) == "Em p\xC3\xA9 MK");
  CHECK(MoveLabel(Action(kStateHit, 4)) == "Derrubado");
  CHECK(MoveLabel(Special(kKen, 10)) == "Chute Especial 1");
  CHECK(MoveLabel(Special(kRyu, 0)) == "Hadoken");
  CHECK(MoveLabel(Special(kRyu, 200)) == "Especial");
  CHECK(MoveLabel(hadoken) == "Hadoken Falso");
  CHECK(MoveLabel(overhead) == "Chute Overhead");
  CHECK(MoveLabel(air_fireball) == "Fireball A\xC3\xA9rea");
  CHECK(MoveLabel(drill) == "Head-First Drill");
  localization::SetActiveLanguage("en");
  CHECK(MoveLabel(Action(kStateCrouch)) == "Crouching");

  std::printf("%d/%d checks passed\n", g_checks - g_failures, g_checks);
  return g_failures == 0 ? 0 : 1;
}
