import Std

/-! Local certificate for controlClasses. A label denotes either the condition
of an empty block or the identity of a block containing instructions. -/
namespace Control

structure Block (n : Nat) where
  label : Nat
  rep : Fin n
  successors : List (Fin n)

variable {n : Nat} (g : Fin n → Block n)

def signature (x : Fin n) : Nat × List (Fin n) :=
  ((g x).label, (g x).successors.map fun y => (g y).rep)

/-- Comparing each block with its representative suffices. -/
def Stable : Prop :=
  ∀ x, (g (g x).rep).rep = (g x).rep ∧ signature g x = signature g (g x).rep

instance : Decidable (Stable g) := by
  unfold Stable
  infer_instance

/-- A finite word of successor indices selects a path. An invalid choice
returns none. A valid path includes the label of its final block. -/
def trace (x : Fin n) : List Nat → Option (List Nat)
  | [] => some [(g x).label]
  | i :: rest => do
    let y ← (g x).successors.get? i
    let tail ← trace y rest
    return (g x).label :: tail

-- Prove the lookup rule directly to keep the certificate axiom-free.
private theorem lookup_map {α β : Type} (f : α → β) (xs : List α) (i : Nat) :
    (xs.map f).get? i = (xs.get? i).map f := by
  induction xs generalizing i with
  | nil => rfl
  | cons _ xs ih =>
    cases i with
    | zero => rfl
    | succ i => exact ih i

theorem same_trace (stable : Stable g) (word : List Nat) (x y : Fin n)
    (same : (g x).rep = (g y).rep) : trace g x word = trace g y word := by
  have agree : ∀ a b, (g a).rep = (g b).rep → signature g a = signature g b := by
    intro x y same
    exact (stable x).2.trans ((congrArg (signature g) same).trans (stable y).2.symm)
  induction word generalizing x y with
  | nil =>
    have label : (g x).label = (g y).label := congrArg Prod.fst (agree x y same)
    unfold trace
    rw [label]
  | cons i rest ih =>
    have eq := agree x y same
    have label : (g x).label = (g y).label := congrArg Prod.fst eq
    have step := congrArg (fun s => s.2.get? i) eq
    simp only [signature, lookup_map] at step
    unfold trace
    rw [label]
    cases hx : (g x).successors.get? i <;> cases hy : (g y).successors.get? i <;>
      rw [hx, hy] at step
    · contradiction
    · contradiction
    · simp only [Option.bind_eq_bind, Option.bind]
      rw [ih _ _ (Option.some.inj step)]

end Control
