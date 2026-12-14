#!/usr/bin/env python3
"""Examples for change_log_writes.py: writes it must refuse, and code it must leave alone."""

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import change_log_writes as guard

UNIT = "rts/Sim/Units/Unit.cpp"
OTHER = "rts/Sim/Units/CommandAI/MobileCAI.cpp"


def found(source: str, rel: str = OTHER) -> list[str]:
    return guard.scan(source, rel)


class Refused(unittest.TestCase):
    def assert_refused(self, source: str, rel: str = OTHER, count: int = 1):
        bad = found(source, rel)
        self.assertEqual(len(bad), count, bad)

    def test_plain_and_compound_assignments(self):
        self.assert_refused("void F(CUnit* u) { u->fireState = 2; }")
        self.assert_refused("void F(CUnit& u) { u.moveState += 1; }")
        self.assert_refused("void F(CWeapon* w) { w -> reloadStatus <<= 1; }")

    def test_parenthesised_steps(self):
        self.assert_refused("void F(CWeapon* w) { (w->reloadStatus)++; }")
        self.assert_refused("void F(CWeapon* w) { ++(w->angleGood); }")
        self.assert_refused("void F(CWeapon* w) { --w->reloadStatus; }")
        self.assert_refused("void F(CWeapon* w) { ((w->reloadStatus))--; }")

    def test_across_lines(self):
        self.assert_refused("void F(CUnit* u)\n{\n\tu->fireState\n\t\t= 2;\n}\n")
        bad = found("void F(CUnit* u)\n{\n\tu->fireState\n\t\t= 2;\n}\n")
        self.assertIn(":3:", bad[0])

    def test_call_receivers(self):
        self.assert_refused("void F(int id) { unitHandler.GetUnit(id)->isCloaked = true; }")
        self.assert_refused("void F(CUnit* u) { u->weapons[0]->reloadStatus = 0; }")

    def test_a_setter_writes_its_field_only(self):
        # in Unit.cpp, SetFireState may write fireState but not moveState
        self.assert_refused("void CUnit::SetFireState(int s) { fireState = s; moveState = s; }", UNIT)

    def test_an_exemption_is_its_function_not_its_file(self):
        self.assert_refused("void CUnit::Update() { fireState = 1; }", UNIT)
        # an exact copy of the setter's line elsewhere in its file
        self.assert_refused("void CUnit::Other(int state) { fireState = state; }", UNIT)

    def test_inline_members_are_qualified_by_their_class(self):
        self.assert_refused("class CUnit { void Other(int s) { fireState = s; } };", "rts/Sim/Units/Unit.h")

    def test_const_casts_of_commands(self):
        self.assert_refused("void F(const Command& c) { Command& m = const_cast<Command&>(c); }")
        self.assert_refused("void F(const CCommandQueue* q) { auto* m = const_cast<CCommandQueue*>(q); }")

    def test_digit_separators(self):
        self.assert_refused("void F(CUnit* u, int n) { if (n > 1'000) u->fireState = 2; }")
        bad = found("void F(CUnit* u, int n)\n{\n\tif (n > 0x7F'FF'FF)\n\t\tu->fireState = 2;\n}\n")
        self.assertEqual(len(bad), 1, bad)
        self.assertIn(":4:", bad[0])
        # a character literal after a prefix is still one
        self.assert_refused("void F(CUnit* u) { wchar_t c = L'='; u->moveState = 1; }")
        # a fraction with a leading dot: both writes, each on its own line
        bad = found("void F(CUnit* u, float n)\n{\n\tif (n > .1'25f) u->fireState = 2;\n\tu->moveState = 1;\n}\n")
        self.assertEqual(len(bad), 2, bad)
        self.assertIn(":3:", bad[0])
        self.assertIn(":4:", bad[1])

    def test_an_unterminated_literal_keeps_line_numbers(self):
        bad = found("void F(CUnit* u)\n{\n\tint c = 'x;\n\tu->moveState = 1;\n}\n")
        self.assertEqual(len(bad), 1, bad)
        self.assertIn(":4:", bad[0])

    def test_macros(self):
        self.assert_refused("#define SET(u) \\\n\t(u)->fireState = 0\nvoid F() {}\n")


class Left(unittest.TestCase):
    def assert_left(self, source: str, rel: str = OTHER):
        self.assertEqual(found(source, rel), [])

    def test_reads_and_comparisons(self):
        self.assert_left("void F(CUnit* u) { int s = u->fireState; if (u->moveState == 2) {} }")
        self.assert_left("void F(CWeapon* w) { bool b = w->reloadStatus <= frame || w->angleGood != x; }")

    def test_other_structs_of_the_same_field_names(self):
        self.assert_left("void F(CUnit* u, Snap& us) { us.fireState = u->fireState; }")
        self.assert_left("void F(Result* result) { result->states.moveState = 1; }")

    def test_declarations_and_initialisers(self):
        self.assert_left("struct S { int fireState = 0; bool angleGood = false; std::int32_t moveState = 0; };")
        self.assert_left("CUnit::CUnit(): fireState(0), moveState(1) {}", UNIT)

    def test_comments_and_literals(self):
        self.assert_left('void F(CUnit* u) { // u->fireState = 2;\n /* u->moveState = 1; */ Log("u->isCloaked = 1"); }')

    def test_the_setters(self):
        self.assert_left(
            "void CUnit::SetFireState(int state) { if (fireState == state) return; fireState = state; }", UNIT
        )
        self.assert_left("void CUnit::CUnit() : CSolidObject() { fireState = FIRESTATE_FIREATWILL; }", UNIT)
        self.assert_left(
            "void CWeapon::SetReloadStatus(int frame) { reloadStatus = frame; }", "rts/Sim/Weapons/Weapon.cpp"
        )

    def test_a_lambda_inside_a_setter_is_the_setter(self):
        self.assert_left("void CUnit::SlowUpdateCloak(bool s) { auto f = [&]() { isCloaked = s; }; f(); }", UNIT)

    def test_the_allowed_const_cast(self):
        self.assert_left(
            "static inline bool AdjustGroundAttackCommand(const Command& c) { Command& cc = const_cast<Command&>(c); }",
            "rts/Sim/Units/CommandAI/CommandAI.cpp",
        )


if __name__ == "__main__":
    unittest.main()
