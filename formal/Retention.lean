import Reachability

/-! For a fixed graph of strong edges *after* all selected replacements.
The relation eligible selects the changed instances of one field whose source
was alive before editing. External roots may be chosen independently. -/
namespace Retention

variable {V : Type} (edge : V → V → Prop)

/-- Union of all postfixed points of the support operator. -/
def Alive (roots : V → Prop) (x : V) : Prop :=
  ∃ group, Stable roots edge group ∧ group x

theorem alive_stable (roots : V → Prop) : Stable roots edge (Alive edge roots) := by
  rintro x ⟨group, stable, member⟩
  cases stable x member with
  | inl root => exact Or.inl root
  | inr incoming =>
    obtain ⟨u, hu, link⟩ := incoming
    exact Or.inr ⟨u, ⟨group, stable, hu⟩, link⟩

theorem completed_trace {roots live : V → Prop} (steps : Trace roots edge live)
    (done : Stable roots edge live) (x : V) : live x ↔ Alive edge roots x := by
  obtain ⟨stable, maximal⟩ := greatest roots edge steps done
  exact ⟨fun hx => ⟨live, stable, hx⟩, maximal _ (alive_stable edge roots) x⟩

/-- Adding roots that are already alive cannot add any survivors. -/
theorem absorbed {roots extra : V → Prop} (h : ∀ x, extra x → Alive edge roots x)
    (x : V) (hx : Alive edge extra x) : Alive edge roots x := by
  let both := fun v => Alive edge roots v ∨ Alive edge extra v
  refine ⟨both, ?_, Or.inr hx⟩
  intro v hv
  have supported : Alive edge roots v ∨ ∃ u, Alive edge extra u ∧ edge u v := by
    cases hv with
    | inl old => exact Or.inl old
    | inr new => exact (alive_stable edge extra v new).imp_left (h v)
  cases supported with
  | inl old =>
    cases alive_stable edge roots v old with
    | inl root => exact Or.inl root
    | inr incoming =>
      obtain ⟨u, hu, link⟩ := incoming
      exact Or.inr ⟨u, Or.inl hu, link⟩
  | inr incoming =>
    obtain ⟨u, hu, link⟩ := incoming
    exact Or.inr ⟨u, Or.inr hu, link⟩

/-- The survivor set used to initialize the checker's forward traversal. -/
def survivors := Alive edge (fun _ => False)

theorem traversal (roots : V → Prop) (x : V) :
    Alive edge roots x ↔ survivors edge x ∨ Reach roots edge x := by
  constructor
  · intro hx
    by_cases hr : Reach roots edge x
    · exact Or.inr hr
    left
    refine ⟨fun v => Alive edge roots v ∧ ¬ Reach roots edge v, ?_, hx, hr⟩
    rintro v ⟨live, unreachable⟩
    cases alive_stable edge roots v live with
    | inl root => exact False.elim (unreachable (.seed root))
    | inr incoming =>
      obtain ⟨u, hu, link⟩ := incoming
      exact Or.inr ⟨u, ⟨hu, fun path => unreachable (.step path link)⟩, link⟩
  · intro h
    cases h with
    | inl old =>
      exact absorbed edge (roots := roots) (extra := fun _ => False)
        (fun _ bad => False.elim bad) x old
    | inr path =>
      refine ⟨Reach roots edge, ?_, path⟩
      intro v hv
      cases hv with
      | seed root => exact Or.inl root
      | step prev link => exact Or.inr ⟨_, prev, link⟩

def Witness (roots : V → Prop) (u v : V) : Prop :=
  Alive edge roots u ∧ ¬ Alive edge roots v

theorem source_suffices {roots : V → Prop} {u v : V} (h : Witness edge roots u v) :
    Witness edge (fun x => x = u) u v := by
  refine ⟨⟨fun x => x = u, fun _ hx => Or.inl hx, rfl⟩, ?_⟩
  exact fun hv => h.2 (absorbed edge (extra := fun x => x = u)
    (fun x eq => eq.symm ▸ h.1) v hv)

variable (eligible : V → V → Prop)

def Finds (held : List V) : Prop :=
  ∃ u v, eligible u v ∧ Witness edge (fun x => x ∈ held) u v

/-- A zero-cost instance takes priority across the entire field. Otherwise
a singleton is optimal among all finite external sets, listed in any order. -/
theorem minimum :
    (∃ roots u v, eligible u v ∧ Witness edge roots u v) ↔
    ∃ (held : List V) (u v : V), eligible u v ∧ Witness edge (fun x => x ∈ held) u v ∧
      (held = [] ∨ held = [u]) ∧
      ∀ other, Finds edge eligible other → held.length ≤ other.length := by
  constructor
  · rintro ⟨roots, u, v, instanceOk, witness⟩
    by_cases empty : Finds edge eligible []
    · obtain ⟨a, b, ok, h⟩ := empty
      exact ⟨[], a, b, ok, h, Or.inl rfl, fun _ _ => Nat.zero_le _⟩
    have single : Witness edge (fun x => x ∈ [u]) u v := by
      simp only [List.mem_singleton]
      exact source_suffices edge witness
    refine ⟨[u], u, v, instanceOk, single, Or.inr rfl, ?_⟩
    intro other found
    cases other with
    | nil => exact False.elim (empty found)
    | cons _ rest => exact Nat.succ_le_succ (Nat.zero_le rest.length)
  · rintro ⟨held, u, v, ok, h, _, _⟩
    exact ⟨_, u, v, ok, h⟩

end Retention
