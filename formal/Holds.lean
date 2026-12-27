import Std

/-! A trace describes one resource. An active token remains usable after
demotion, but a demoted token no longer contributes to strong ownership.
We compare all prefixes, including the state immediately after the last op.
A trace can end with outstanding holds. A dead resource cannot be revived. -/
namespace Holds

inductive Op where
  | acquire (token : Nat)
  | release (token : Nat)
  | use (token : Nat)
  deriving DecidableEq, Repr

structure State where
  started : Bool
  active : List Nat

def initial : State := ⟨false, []⟩

def step (s : State) : Op → State
  | .acquire i => ⟨true, i :: s.active⟩
  | .release i => { s with active := s.active.erase i }
  | .use _ => s

def run (s : State) : List Op → State
  | [] => s
  | op :: tail => run (step s op) tail

def Legal (s : State) : List Op → Prop
  | [] => True
  | .acquire i :: _ => i ∉ s.active ∧ (s.started = false ∨ s.active ≠ [])
  | .release i :: _ | .use i :: _ => i ∈ s.active

def Live (removed : List Nat) (s : State) : Prop :=
  ∃ i ∈ s.active, i ∉ removed

def Prefixes (removed : List Nat) (s : State) (trace : List Op) : Prop :=
  ∀ pre rest : List Op, trace = pre ++ rest →
    (Live [] (run s pre) ↔ Live removed (run s pre)) ∧ Legal (run s pre) rest

def Spec (removed : List Nat) (trace : List Op) : Prop :=
  Prefixes removed initial trace

def guardLive (removed : List Nat) (s : State) : Bool :=
  s.active.isEmpty || s.active.any (fun i => decide (i ∉ removed))

def guardOp (s : State) : Op → Bool
  | .acquire i => decide (i ∉ s.active ∧ (s.started = false ∨ s.active ≠ []))
  | .release i | .use i => decide (i ∈ s.active)

def scan (removed : List Nat) (s : State) : List Op → Bool
  | [] => guardLive removed s
  | op :: rest => guardLive removed s && guardOp s op && scan removed (step s op) rest

private theorem guardLive_iff (r : List Nat) (s : State) :
    guardLive r s = true ↔ (Live [] s ↔ Live r s) := by
  unfold guardLive Live
  cases s.active with
  | nil => simp
  | cons i xs =>
    have h : ∃ j ∈ i :: xs, j ∉ ([] : List Nat) := ⟨i, by simp⟩
    simp only [h, true_iff, Bool.or_eq_true, List.any_eq_true]
    simp

private theorem guardOp_iff (s : State) (op : Op) (rest : List Op) :
    guardOp s op = true ↔ Legal s (op :: rest) := by
  cases op <;> simp [guardOp, Legal]

private theorem scan_iff (r : List Nat) (s : State) (trace : List Op) :
    scan r s trace = true ↔ Prefixes r s trace := by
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
        guardOp_iff s op ops, ih]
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

theorem check_iff (r : List Nat) (trace : List Op) :
    scan r initial trace = true ↔ Spec r trace := scan_iff r initial trace

theorem check_false_iff (r : List Nat) (trace : List Op) :
    scan r initial trace = false ↔ ¬ Spec r trace := by
  rw [← check_iff]
  cases scan r initial trace <;> simp

theorem valid_use {r : List Nat} {trace : List Op} (ok : Spec r trace)
    (pre post : List Op) (i : Nat) (split : trace = pre ++ (.use i :: post)) :
    i ∈ (run initial pre).active ∧ Live r (run initial pre) := by
  obtain ⟨live, legal⟩ := ok pre _ split
  exact ⟨legal, live.mp ⟨i, legal, by simp⟩⟩

theorem witness_iff (r : List Nat) (s : State) :
    guardLive r s = false ↔ Live [] s ∧ ¬ Live r s := by
  have sub : Live r s → Live [] s := by
    rintro ⟨i, hi, _⟩
    exact ⟨i, hi, by simp⟩
  rw [← Bool.not_eq_true, guardLive_iff]
  constructor
  · intro hn
    by_cases h : Live [] s
    · exact ⟨h, fun hr => hn ⟨fun _ => hr, sub⟩⟩
    · exact False.elim (hn ⟨fun x => False.elim (h x), sub⟩)
  · rintro ⟨h, hn⟩ eq
    exact hn (eq.mp h)

#print axioms check_iff
#print axioms check_false_iff
#print axioms valid_use
#print axioms witness_iff

end Holds
