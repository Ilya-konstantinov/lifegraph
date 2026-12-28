-- A finite deletion trace starts with all objects in the modeled universe.
-- No claim here about extraction, termination or C++ destructor side effects.
namespace Retention
variable {V : Type} (root : V → Prop) (edge : V → V → Prop)

def Supported (live : V → Prop) (v : V) : Prop :=
  root v ∨ ∃ u, live u ∧ edge u v

def Stable (live : V → Prop) : Prop :=
  ∀ v, live v → Supported root edge live v

inductive Trace : (V → Prop) → Prop where
  | start : Trace (fun _ => True)
  | drop {live : V → Prop} (prev : Trace live) (v : V)
      (zero : ¬ Supported root edge live v) :
      Trace (fun x => live x ∧ x ≠ v)

theorem preserves {live group : V → Prop}
    (steps : Trace root edge live) (closed : Stable root edge group) :
    ∀ x, group x → live x := by
  induction steps with
  | start => exact fun _ _ => True.intro
  | @drop prev _ v zero ih =>
    intro x hx
    refine ⟨ih x hx, ?_⟩
    intro eq
    subst x
    apply zero
    cases closed v hx with
    | inl h => exact Or.inl h
    | inr h =>
      obtain ⟨u, hu, e⟩ := h
      exact Or.inr ⟨u, ih u hu, e⟩

theorem greatest {live : V → Prop} (steps : Trace root edge live)
    (done : Stable root edge live) :
    Stable root edge live ∧
      ∀ group, Stable root edge group → ∀ v, group v → live v :=
  ⟨done, fun _ h => preserves root edge steps h⟩

inductive Reach : V → Prop where
  | seed {v} : root v → Reach v
  | step {u v} : Reach u → edge u v → Reach v

theorem reachable_stays {live : V → Prop} (steps : Trace root edge live) :
    ∀ v, Reach root edge v → live v := by
  apply preserves root edge steps
  intro v hv
  cases hv with
  | seed h => exact Or.inl h
  | step h e => exact Or.inr ⟨_, h, e⟩

theorem cycle_stays {live cycle : V → Prop} (steps : Trace root edge live)
    (incoming : ∀ v, cycle v → ∃ u, cycle u ∧ edge u v) :
    ∀ v, cycle v → live v :=
  preserves root edge steps (fun v h => Or.inr (incoming v h))
end Retention
