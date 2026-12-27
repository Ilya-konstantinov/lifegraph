import Std

/-! A finite placement certificate. Regions denote disjoint storage.
Times and addresses are half-open intervals. Distinct indices in the
input list cannot denote the same object, even across regions. -/
namespace Placement

structure Row where
  key : Nat
  start : Int
  stop : Int
  uses : List Int
  size : Nat
  alignment : Nat
  offset : Nat
  region : Nat
  capacity : Nat
  baseAlign : Nat
  ownerStart : Int
  ownerStop : Int

def WithinOwner (r : Row) : Prop :=
  r.start < r.stop ∧ r.ownerStart ≤ r.start ∧ r.stop ≤ r.ownerStop ∧
  (∀ t ∈ r.uses, r.start ≤ t ∧ t < r.stop) ∧
  0 < r.size ∧ 0 < r.alignment ∧ 0 < r.baseAlign ∧
  r.offset % r.alignment = 0 ∧ r.baseAlign % r.alignment = 0 ∧
  r.offset + r.size ≤ r.capacity

instance (r : Row) : Decidable (WithinOwner r) := by
  unfold WithinOwner
  infer_instance

def Compatible (a b : Row) : Prop :=
  a.key ≠ b.key ∧ (a.region = b.region →
    a.capacity = b.capacity ∧ a.baseAlign = b.baseAlign ∧
    a.ownerStart = b.ownerStart ∧ a.ownerStop = b.ownerStop ∧
    (a.stop ≤ b.start ∨ b.stop ≤ a.start ∨
     a.offset + a.size ≤ b.offset ∨ b.offset + b.size ≤ a.offset))

instance (a b : Row) : Decidable (Compatible a b) := by
  unfold Compatible
  infer_instance

def Feasible (rows : List Row) : Prop :=
  (∀ r ∈ rows, WithinOwner r) ∧ rows.Pairwise Compatible

instance (rows : List Row) : Decidable (Feasible rows) := by
  unfold Feasible
  infer_instance

end Placement
