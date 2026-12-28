import Std

/-! Bounded disjunctions of configurations in an ownership analysis.
Overflow loses all precision. The reachability theorem requires the key to
respect the transition relation and the final worklist result to be closed.
Neither assumption is inferred about the C++ implementation by this file. -/
namespace Domain

variable {K S O P : Type}

inductive Disj (K : Type) where
  | finite (keys : List K)
  | top

def Covers (d : Disj K) (k : K) : Prop :=
  match d with
  | .finite ks => k ∈ ks
  | .top => True

/-- Top also records failure to finish, even if a finite set happens to
enumerate every key. -/
def Below : Disj K → Disj K → Prop
  | _, .top => True
  | .top, .finite _ => False
  | .finite xs, .finite ys => xs ⊆ ys

theorem coverage_mono {a b : Disj K} (le : Below a b) {k : K}
    (h : Covers a k) : Covers b k := by
  cases a <;> cases b <;> simp [Below, Covers] at *
  exact le h

section Bounded
variable [DecidableEq K]

def distinct : List K → List K
  | [] => []
  | x :: xs => if x ∈ xs then distinct xs else x :: distinct xs

@[simp] theorem mem_distinct (x : K) (xs : List K) :
    x ∈ distinct xs ↔ x ∈ xs := by
  induction xs with
  | nil => simp [distinct]
  | cons y ys ih =>
    rw [distinct]
    split
    · rename_i h
      rw [ih, List.mem_cons]
      exact ⟨Or.inr, fun p => p.elim (fun e => e.symm ▸ h) id⟩
    · simp [ih]

theorem distinct_nodup (xs : List K) : (distinct xs).Nodup := by
  induction xs with
  | nil => simp [distinct]
  | cons x xs ih =>
    rw [distinct]
    split <;> simp_all [List.nodup_cons]

private theorem length_bound {xs ys : List K} (nd : xs.Nodup)
    (sub : xs ⊆ ys) : xs.length ≤ ys.length := by
  induction xs generalizing ys with
  | nil => simp
  | cons x xs ih =>
    obtain ⟨fresh, tail⟩ := List.nodup_cons.mp nd
    have mem : x ∈ ys := sub (by simp)
    have rest : xs ⊆ ys.erase x := by
      intro y hy
      have ne : y ≠ x := fun e => fresh (e ▸ hy)
      exact (List.mem_erase_of_ne ne).mpr (sub (by simp [hy]))
    have h := ih tail rest
    rw [List.length_erase_of_mem mem] at h
    cases ys with
    | nil => simp at mem
    | cons => simp_all

def bound (limit : Nat) (keys : List K) : Disj K :=
  if (distinct keys).length ≤ limit then .finite (distinct keys) else .top

def join (limit : Nat) : Disj K → Disj K → Disj K
  | .finite xs, .finite ys => bound limit (xs ++ ys)
  | _, _ => .top

theorem join_covers (limit : Nat) (a b : Disj K) (k : K)
    (h : Covers a k ∨ Covers b k) : Covers (join limit a b) k := by
  cases a <;> cases b <;> simp only [join] <;> try exact True.intro
  unfold bound
  split <;> simp [Covers] at *
  exact h

theorem overflow_iff (limit : Nat) (xs ys : List K) :
    join limit (.finite xs) (.finite ys) = .top ↔
      limit < (distinct (xs ++ ys)).length := by
  rw [join, bound]
  split
  · exact ⟨fun h => by contradiction, fun h => False.elim (Nat.not_lt_of_le (by assumption) h)⟩
  · exact ⟨fun _ => Nat.lt_of_not_ge (by assumption), fun _ => rfl⟩

theorem finite_exact {limit : Nat} {a b : Disj K} {ks : List K}
    (h : join limit a b = .finite ks) :
    ks.Nodup ∧ ks.length ≤ limit ∧ ∀ k, k ∈ ks ↔ Covers a k ∨ Covers b k := by
  cases a <;> cases b <;> simp [join] at h
  unfold bound at h
  split at h
  · cases h
    exact ⟨distinct_nodup _, by assumption, fun k => by simp [Covers]⟩
  · contradiction

private theorem bound_mono (limit : Nat) {xs ys : List K} (sub : xs ⊆ ys) :
    Below (bound limit xs) (bound limit ys) := by
  have inc : distinct xs ⊆ distinct ys := by
    intro k hk
    exact (mem_distinct _ _).mpr (sub ((mem_distinct _ _).mp hk))
  have len := length_bound (distinct_nodup _) inc
  unfold bound
  split <;> split <;> simp [Below] <;> first | exact inc | omega

theorem join_mono (limit : Nat) {a b c d : Disj K} (ac : Below a c) (bd : Below b d) :
    Below (join limit a b) (join limit c d) := by
  cases a <;> cases b <;> cases c <;> cases d <;> simp [Below, join] at *
  apply bound_mono
  intro k hk
  exact List.mem_append.mpr ((List.mem_append.mp hk).imp (fun h => ac h) (fun h => bd h))


/-- The order on finite elements ignores the presentation order. The upper
bound must belong to the same bounded domain for leastness to hold. -/
def Admissible (limit : Nat) : Disj K → Prop
  | .top => True
  | .finite ks => ks.Nodup ∧ ks.length ≤ limit

theorem join_least (limit : Nat) {a b upper : Disj K}
    (valid : Admissible limit upper) (ha : Below a upper) (hb : Below b upper) :
    Below (join limit a b) upper := by
  cases upper with
  | top => cases join limit a b <;> trivial
  | finite ks =>
    cases a with
    | top => contradiction
    | finite xs =>
      cases b with
      | top => contradiction
      | finite ys =>
        have sub : distinct (xs ++ ys) ⊆ ks := by
          intro k h
          exact (List.mem_append.mp ((mem_distinct k _).mp h)).elim
            (fun hx => ha hx) (fun hy => hb hy)
        have hlen := Nat.le_trans (length_bound (distinct_nodup _) sub) valid.2
        simp only [join, bound, if_pos hlen]
        exact sub

end Bounded

inductive Reachable (step : S → S → Prop) (initial : S) : S → Prop where
  | start : Reachable step initial initial
  | advance {s t : S} : Reachable step initial s → step s t → Reachable step initial t

/-- Equal keys admit matching successor keys, even if diagnostic paths differ. -/
def Simulates (step : S → S → Prop) (key : S → K) : Prop :=
  ∀ s r t, key s = key r → step s t → ∃ u, step r u ∧ key t = key u

/-- It suffices to expand one representative for each reached key. -/
def Closed (step : S → S → Prop) (key : S → K) (seen : List K) : Prop :=
  ∀ k ∈ seen, ∃ r, key r = k ∧ ∀ u, step r u → key u ∈ seen

theorem reached_covers {step : S → S → Prop} {key : S → K} {seen : List K}
    {initial t : S} (sim : Simulates step key) (closed : Closed step key seen)
    (start : key initial ∈ seen) (path : Reachable step initial t) : key t ∈ seen := by
  induction path with
  | start => exact start
  | @advance s t _ edge ih =>
    obtain ⟨r, eq, next⟩ := closed (key s) ih
    obtain ⟨u, move, same⟩ := sim s r t eq.symm edge
    rw [same]
    exact next u move

/-- Fixed owners include manual and external roots. Each other live owner
records an object and the source site that could be changed to a borrow. -/
def Live (fixed : List O) (owners : List (O × P)) (kept : List P) (o : O) : Prop :=
  o ∈ fixed ∨ ∃ p ∈ kept, (o,p) ∈ owners

theorem rename_live {O' : Type} (rename : O → O')
    (inj : ∀ a b, rename a = rename b → a = b)
    (fixed : List O) (owners : List (O × P)) (kept : List P) (o : O) :
    Live (fixed.map rename) (owners.map (fun x => (rename x.1, x.2))) kept (rename o)
    ↔ Live fixed owners kept o := by
  have same : ∀ a b, rename a = rename b ↔ a = b :=
    fun a b => ⟨inj a b, congrArg rename⟩
  simp [Live, List.mem_map, same]

/-- Each object with no fixed owner creates one requirement: retain a
site owning that same object. Simultaneously satisfying these rows preserves
the entire live set at this checkpoint, including unobserved objects. -/
theorem owner_coverage [DecidableEq O] (fixed : List O) (owners : List (O × P)) (kept : List P)
    (hit : ∀ o, o ∉ fixed → (∃ p, (o,p) ∈ owners) → ∃ p ∈ kept, (o,p) ∈ owners)
    (o : O) : Live fixed owners kept o ↔ o ∈ fixed ∨ ∃ p, (o,p) ∈ owners := by
  constructor
  · intro h
    rcases h with root | ⟨p, _, member⟩
    · exact Or.inl root
    · exact Or.inr ⟨p, member⟩
  · intro h
    by_cases root : o ∈ fixed
    · exact Or.inl root
    · exact Or.inr (hit o root (h.resolve_left root))


/-- Raw slot liveness is backward may-liveness. A stable solution has to
contain every incoming read and propagate each surviving successor fact. -/
inductive ReadBeforeWrite (edge : K → K → Prop) (uses defines : K → P → Prop)
    (slot : P) : K → Prop where
  | here {b} : uses b slot → ReadBeforeWrite edge uses defines slot b
  | later {b c} : edge b c → ¬ defines b slot →
      ReadBeforeWrite edge uses defines slot c → ReadBeforeWrite edge uses defines slot b

theorem forget_raw {edge : K → K → Prop} {uses defines liveIn : K → P → Prop}
    (reads : ∀ b p, uses b p → liveIn b p)
    (propagate : ∀ b c p, edge b c → ¬ defines b p → liveIn c p → liveIn b p)
    {slot : P} {block : K} (dead : ¬ liveIn block slot) :
    ¬ ReadBeforeWrite edge uses defines slot block := by
  intro path
  apply dead
  clear dead
  induction path with
  | here h => exact reads _ _ h
  | later e d _ ih => exact propagate _ _ _ e d ih

end Domain
