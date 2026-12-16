-- MergedWorlds Meta Progression, Lane Core meta80 (Nathan 2026-12-15): Meta Points come from the PRIMARY class only, and a copy of the grid is
-- keyed by the ORDERED pair (Primary, Secondary) instead of the sorted pair (D1756 amended).  Rows written before this were keyed and earned
-- under the old rules (sorted pairs, two halves plus astral points).  Nathan: no migration, nothing is live (dev and test characters only), so
-- every copy and layout is cleared and each character starts every ordered pair empty: its earned points are worked out again from the
-- Primary at the next login.  The astral points are no longer counted: astral_earned is zeroed (the column stays; a later round drops it).
-- The seen pair goes back to none, so the first login after this makes the live copy silently.  Plain DELETE and UPDATE: safe to run again
-- (Updates.Redundancy = 1).  mw_character_meta_source and test_points are kept.

DELETE FROM `mw_character_meta_node`;
DELETE FROM `mw_character_meta_combo`;
UPDATE `mw_character_meta` SET `astral_earned` = 0, `seen_a_world` = 255, `seen_a_key` = 0, `seen_b_world` = 255, `seen_b_key` = 0;
