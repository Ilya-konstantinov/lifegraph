import Std

/-! A certificate for a single abstract count on a finite CFG. The graph,
contract and mapping of source locations to event IDs are inputs. -/
namespace Count

structure State where
  original : Nat
  edited : Nat
  dead : Bool
  deriving DecidableEq

inductive Event where
  | acquire (site : Nat)
  | release (site : Nat)
  | use (site : Nat)

structure Block (n : Nat) where
  events : List Event
  successors : List (Fin n)
  states : List State

structure Model (n : Nat) where
  holds : Nat
  entry : Fin n
  remove : List Nat
  blocks : List (Block n)
  size : blocks.length = n
  stableCopy : Bool := false

variable {n : Nat} (m : Model n)

def Model.block (g : Model n) (i : Fin n) : Block n :=
  g.blocks.get ⟨i.val, g.size.symm ▸ i.isLt⟩

theorem block_mem (i : Fin n) : m.block i ∈ m.blocks :=
  List.get_mem _ _ _

def initial : State := ⟨m.holds, m.holds, false⟩

/-- Total transition, even on a bad path. Legality is proved separately,
so a failed guard cannot silently prune an execution from the theorem. -/
def step (s : State) : Event → State
  | .acquire i =>
    ⟨s.original + 1, if i ∈ m.remove then s.edited else s.edited + 1, false⟩
  | .release i =>
    ⟨s.original - 1, if i ∈ m.remove then s.edited else s.edited - 1, s.original == 1⟩
  | .use _ => s

/-- A stable copy has one syntactic acquisition, possibly several exit
destructors and at least one use. Only the count operations are erased. -/
def CopyShape : Prop :=
  let events := m.blocks.bind Block.events
  let acquires := events.filterMap fun e => match e with
    | .acquire i => some i
    | _ => none
  let releases := events.filterMap fun e => match e with
    | .release i => some i
    | _ => none
  let uses := events.filterMap fun e => match e with
    | .use i => some i
    | _ => none
  m.holds = 1 ∧ acquires.length = 1 ∧ releases ≠ [] ∧ uses ≠ [] ∧
    (acquires ++ releases).Nodup ∧ m.remove.Nodup ∧
    (∀ i ∈ acquires ++ releases, i ∈ m.remove) ∧
    (∀ i ∈ m.remove, i ∈ acquires ++ releases) ∧ (∀ i ∈ uses, i ∉ m.remove)

instance : Decidable (CopyShape m) := by unfold CopyShape; infer_instance

def CopyGuard (s : State) : Event → Prop
  | .acquire i => s.original = 1 ∧ i ∈ m.remove
  | .release i => s.original = 2 ∧ i ∈ m.remove
  | .use i => s.original = 2 ∧ i ∉ m.remove

instance (s : State) (e : Event) : Decidable (CopyGuard m s e) := by
  cases e <;> unfold CopyGuard <;> infer_instance

def Valid (s : State) : Prop :=
  m.holds ≤ s.edited ∧ s.edited ≤ s.original ∧
  (0 < s.original ↔ 0 < s.edited) ∧ (s.dead = true → s.original = 0) ∧
  (m.stableCopy = true → s.edited = 1 ∧ (s.original = 1 ∨ s.original = 2))

def Guard (s : State) (e : Event) : Prop :=
  s.dead = false ∧ (m.stableCopy = true → CopyGuard m s e) ∧ match e with
  | .acquire _ => True
  | .release i => m.holds < s.original ∧ (i ∉ m.remove → m.holds < s.edited)
  | .use i => i ∉ m.remove ∧ 0 < s.original ∧ 0 < s.edited

def Exit (s : State) : Prop := s.original = m.holds ∧ s.edited = m.holds

/-- All remaining events are legal and every successor accepts the output. -/
def SafeAt (b : Block n) (s : State) : List Event → Prop
  | [] => Valid m s ∧
    (b.successors = [] → Exit m s) ∧
    ∀ c ∈ b.successors, s ∈ (m.block c).states
  | e :: tail => Valid m s ∧ Guard m s e ∧ SafeAt b (step m s e) tail

instance (s : State) : Decidable (Valid m s) := by unfold Valid; infer_instance

instance (s : State) (e : Event) : Decidable (Guard m s e) := by
  cases e <;> unfold Guard <;> simp only <;> infer_instance

instance decideSafeAt (b : Block n) (s : State) (es : List Event) : Decidable (SafeAt m b s es) :=
  match es with
  | [] => by unfold SafeAt Exit; infer_instance
  | e :: tail => by
    unfold SafeAt
    letI := decideSafeAt b (step m s e) tail
    infer_instance

def Closed : Prop :=
  initial m ∈ (m.block m.entry).states ∧
  (m.stableCopy = true → CopyShape m) ∧
  m.blocks.all (fun b => b.states.all fun s => decide (SafeAt m b s b.events)) = true

instance : Decidable (Closed m) := by unfold Closed; infer_instance

theorem row (checked : Closed m) (b : Fin n) (s : State)
    (mem : s ∈ (m.block b).states) : SafeAt m (m.block b) s (m.block b).events := by
  have block := List.all_eq_true.mp checked.2.2 _ (block_mem m b)
  exact of_decide_eq_true (List.all_eq_true.mp block s mem)

/-- The semantics does not consult the proposed state table. -/
inductive Reach : Fin n → State → List Event → Prop where
  | start : Reach m.entry (initial m) (m.block m.entry).events
  | event {b s e tail} : Reach b s (e :: tail) → Reach b (step m s e) tail
  | branch {b s c} : Reach b s [] → c ∈ (m.block b).successors →
      Reach c s (m.block c).events

theorem all_paths (checked : Closed m) {b s es} (path : Reach m b s es) :
    SafeAt m (m.block b) s es := by
  induction path with
  | start => exact row m checked _ _ checked.1
  | event _ ih =>
    unfold SafeAt at ih
    exact ih.2.2
  | branch _ next ih =>
    unfold SafeAt at ih
    exact row m checked _ _ (ih.2.2 _ next)

theorem invariant (checked : Closed m) {b s es} (path : Reach m b s es) :
    Valid m s := by
  have safe := all_paths m checked path
  cases es <;> unfold SafeAt at safe <;> exact safe.1

theorem legal (checked : Closed m) {b s e tail} (path : Reach m b s (e :: tail)) :
    Guard m s e ∧ Valid m (step m s e) :=
  ⟨(show Valid m s ∧ Guard m s e ∧ _ from all_paths m checked path).2.1,
   invariant m checked (.event path)⟩

theorem balanced (checked : Closed m) {b s} (path : Reach m b s [])
    (exitBlock : (m.block b).successors = []) : Exit m s := by
  have safe := all_paths m checked path
  unfold SafeAt at safe
  exact safe.2.1 exitBlock

theorem copy_invariant (checked : Closed m) (copy : m.stableCopy = true)
    {b s es} (path : Reach m b s es) :
    s.edited = 1 ∧ (s.original = 1 ∨ s.original = 2) :=
  (invariant m checked path).2.2.2.2 copy

theorem copy_event (checked : Closed m) (copy : m.stableCopy = true)
    {b s e tail} (path : Reach m b s (e :: tail)) :
    s.edited = 1 ∧ CopyGuard m s e ∧ (step m s e).edited = 1 :=
  ⟨(copy_invariant m checked copy path).1, (legal m checked path).1.2.1 copy,
   (copy_invariant m checked copy (.event path)).1⟩

end Count
