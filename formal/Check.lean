import Std

/-!
One object, finitely many occupied slots. Slot 0 initially owns the object.
A slot's presence records its non-null bit. The bit is the same in both runs:
the transformation changes only which slots contribute to ownership. Copying
from the chosen raw slot is forbidden, even if it is currently empty.
-/
namespace Life

inductive Op where
  | copy (dst src : Nat)
  | clear (i : Nat)
  | use (i : Nat)
  deriving Repr, DecidableEq

abbrev State := List Nat

def removeSlot (s : State) (i : Nat) : State :=
  s.filter (fun j => decide (j ≠ i))

def step (s : State) : Op → State
  | .copy dst src =>
    if src ∈ s then dst :: removeSlot s dst else removeSlot s dst
  | .clear i => removeSlot s i
  | .use _ => s

def run (s : State) : List Op → State
  | [] => s
  | op :: ops => run (step s op) ops

/-- All occupied slots count as owners in the original run. -/
def OriginalLive (s : State) : Prop := ∃ i, i ∈ s

/-- The selected slot does not count towards the transformed strong count. -/
def StrongLive (candidate : Nat) (s : State) : Prop :=
  ∃ i, i ∈ s ∧ i ≠ candidate

def Legal (candidate : Nat) (s : State) : List Op → Prop
  | .copy _ src :: _ => src ≠ candidate
  | .use i :: _ => i ∈ s
  | _ => True

/-- Quantify over all splits, including the empty and complete prefixes.
At a split, check liveness in both directions and legality of the next op. -/
def Prefixes (candidate : Nat) (s : State) (trace : List Op) : Prop :=
  ∀ pre rest : List Op, trace = pre ++ rest →
    (OriginalLive (run s pre) ↔ StrongLive candidate (run s pre)) ∧
    Legal candidate (run s pre) rest

def Spec (candidate : Nat) (trace : List Op) : Prop :=
  candidate > 0 ∧ Prefixes candidate [0] trace

def guardLive (c : Nat) (s : State) : Bool :=
  s.isEmpty || s.any (fun i => decide (i ≠ c))

def guardOp (c : Nat) (s : State) : Op → Bool
  | .copy _ src => decide (src ≠ c)
  | .clear _ => true
  | .use i => decide (i ∈ s)

def scan (c : Nat) (s : State) : List Op → Bool
  | [] => guardLive c s
  | op :: ops => guardLive c s && guardOp c s op && scan c (step s op) ops

def check (candidate : Nat) (trace : List Op) : Bool :=
  decide (candidate > 0) && scan candidate [0] trace

private theorem guardLive_iff (c : Nat) (s : State) :
    guardLive c s = true ↔ (OriginalLive s ↔ StrongLive c s) := by
  cases s with
  | nil => simp [guardLive, OriginalLive, StrongLive]
  | cons i xs =>
    have h : OriginalLive (i :: xs) := ⟨i, by simp⟩
    simp only [h, true_iff]
    unfold guardLive StrongLive
    rw [Bool.or_eq_true, List.any_eq_true]
    simp

private theorem guardOp_iff (c : Nat) (s : State) (op : Op) (ops : List Op) :
    guardOp c s op = true ↔ Legal c s (op :: ops) := by
  cases op <;> simp [guardOp, Legal]

private theorem scan_iff (c : Nat) (s : State) (trace : List Op) :
    scan c s trace = true ↔ Prefixes c s trace := by
  induction trace generalizing s with
  | nil =>
    rw [scan, guardLive_iff]
    constructor
    · intro h pre rest eq
      cases pre with
      | nil =>
        change [] = rest at eq
        subst rest
        exact ⟨h, trivial⟩
      | cons op pre => cases eq
    · intro h
      exact (h [] [] rfl).1
  | cons op ops ih =>
    rw [scan, Bool.and_eq_true, Bool.and_eq_true, guardLive_iff,
        guardOp_iff c s op ops, ih]
    constructor
    · rintro ⟨first, tail⟩ pre rest eq
      cases pre with
      | nil =>
        change op :: ops = rest at eq
        subst rest
        exact first
      | cons a pre =>
        change op :: ops = a :: (pre ++ rest) at eq
        obtain ⟨rfl, h⟩ := List.cons.inj eq
        exact tail pre rest h
    · intro h
      refine ⟨h [] (op :: ops) rfl, ?_⟩
      intro pre rest eq
      exact h (op :: pre) rest (congrArg (List.cons op) eq)

theorem check_iff (candidate : Nat) (trace : List Op) :
    check candidate trace = true ↔ Spec candidate trace := by
  rw [check, Bool.and_eq_true, decide_eq_true_eq, scan_iff, Spec]

theorem check_false_iff (candidate : Nat) (trace : List Op) :
    check candidate trace = false ↔ ¬ Spec candidate trace := by
  rw [← check_iff]
  cases check candidate trace <;> simp

/-- Every transformed use reads a non-null slot while a strong owner exists. -/
theorem transformed_uses_valid {candidate : Nat} {trace : List Op}
    (ok : check candidate trace = true) (pre post : List Op) (i : Nat)
    (split : trace = pre ++ (.use i :: post)) :
    i ∈ run [0] pre ∧ StrongLive candidate (run [0] pre) := by
  obtain ⟨live, legal⟩ := ((check_iff candidate trace).mp ok).2 pre _ split
  exact ⟨legal, live.mp ⟨i, legal⟩⟩

#print axioms check_iff
#print axioms check_false_iff
#print axioms transformed_uses_valid

end Life
