import Std

/-! A site is a candidate ownership operation. A requirement lists alternatives
for retaining an owner at one modeled point. This finite theorem checks the
exported constraints only. Extraction, reachability and optimality are outside
its scope. -/
namespace Owners

def Covers (count : Nat) (kept borrowed : List Nat) (requirements : List (List Nat)) : Prop :=
  (kept ++ borrowed).Nodup ∧
  (∀ site ∈ kept ++ borrowed, site < count) ∧
  (∀ site ∈ List.range count, site ∈ kept ++ borrowed) ∧
  (∀ clause ∈ requirements, (∀ site ∈ clause, site < count) ∧
    ∃ site ∈ clause, site ∈ kept)

instance (n : Nat) (k b : List Nat) (r : List (List Nat)) : Decidable (Covers n k b r) := by
  unfold Covers
  infer_instance

end Owners
