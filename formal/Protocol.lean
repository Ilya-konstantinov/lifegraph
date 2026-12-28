import Std

/-! Safety for any schedule extending the shutdown edges. Times are event
positions in a linear extension. Each callback denotes one invocation attempt.
This abstraction assumes a completed drain. It does not prove progress,
correctness of the search, or correspondence with an extracted program. -/
namespace Protocol

structure Schedule (Callback Field : Type) where
  attempt : Callback → Nat
  finish : Callback → Nat
  unsubscribe : Nat
  drain : Nat
  teardown : Field → Nat
  destroy : Nat
  release : Nat
  paired : ∀ c, attempt c < finish c

variable {Callback Field : Type} (s : Schedule Callback Field)

/-- One subscription, initially open. A suppressed attempt never becomes
active, even if its matching end appears after release. -/
def Active (c : Callback) (t : Nat) : Prop :=
  s.attempt c < s.unsubscribe ∧ s.attempt c < t ∧ t ≤ s.finish c

def Quiet (t : Nat) : Prop := ∀ c, ¬ Active s c t

/-- Only fields used by callbacks need the edge from drain. The direct edge
to destruction covers the case with no explicit field teardown. -/
structure Barrier (used : Field → Prop) : Prop where
  disconnect : s.unsubscribe < s.drain
  fields : ∀ f, used f → s.drain < s.teardown f
  beforeDestroy : ∀ f, s.teardown f < s.destroy
  drained : s.drain < s.destroy
  destroyed : s.destroy < s.release

theorem suppressed_inactive (c : Callback) (late : s.unsubscribe < s.attempt c)
    (t : Nat) : ¬ Active s c t := by
  intro active
  exact Nat.not_lt_of_ge (Nat.le_of_lt late) active.1

theorem admitted_finishes (closed : s.unsubscribe < s.drain)
    (waited : Quiet s s.drain) (c : Callback)
    (admitted : s.attempt c < s.unsubscribe) : s.finish c < s.drain := by
  apply Nat.lt_of_not_ge
  intro pending
  exact waited c ⟨admitted, Nat.lt_trans admitted closed, pending⟩

theorem quiet_after_drain (closed : s.unsubscribe < s.drain)
    (waited : Quiet s s.drain) (t : Nat) (later : s.drain ≤ t) : Quiet s t := by
  intro c active
  have ended := admitted_finishes s closed waited c active.1
  exact Nat.not_le_of_lt ended (Nat.le_trans later active.2.2)

theorem barrier_suffices {used : Field → Prop} (edges : Barrier s used)
    (waited : Quiet s s.drain) :
    (∀ f, used f → Quiet s (s.teardown f)) ∧ Quiet s s.destroy ∧ Quiet s s.release := by
  have quiet := quiet_after_drain s edges.disconnect waited
  exact ⟨fun f h => quiet _ (Nat.le_of_lt (edges.fields f h)),
    quiet _ (Nat.le_of_lt edges.drained),
    quiet _ (Nat.le_of_lt (Nat.lt_trans edges.drained edges.destroyed))⟩

end Protocol
