import Std

/-! Independent feasibility specification for a proposed finite architecture.
Node, group and alternative names occupy separate namespaces of natural numbers.
An edge (x,y) means that x must occur strictly earlier than y.
This checks a supplied witness, not optimality, progress or C++ extraction. -/
namespace Architecture

abbrev Edge := Nat × Nat

structure Alternative where
  key : Nat
  cost : Nat
  edges : List Edge
  needs : List Nat
  forbids : List Nat

structure Group where
  key : Nat
  options : List Alternative

structure Problem where
  nodes : List Nat
  edges : List Edge
  groups : List Group

structure Plan where
  order : List Nat
  choices : List (Nat × Nat)
  cost : Nat

def picked (p : Plan) (g : Group) : List Alternative :=
  g.options.filter (fun a => decide ((g.key, a.key) ∈ p.choices))

def selected (m : Problem) (p : Plan) : List Alternative :=
  m.groups.bind (picked p)

def ordered (order : List Nat) (edges : List Edge) : Prop :=
  ∀ e ∈ edges, e.1 ∈ order ∧ e.2 ∈ order ∧
    order.indexOf e.1 < order.indexOf e.2

instance (order : List Nat) (edges : List Edge) : Decidable (ordered order edges) := by
  unfold ordered
  infer_instance

def compatible (order ids : List Nat) (a : Alternative) : Prop :=
  ordered order a.edges ∧
  (∀ i ∈ a.needs, i ∈ ids) ∧ (∀ i ∈ a.forbids, i ∉ ids)

instance (order ids : List Nat) (a : Alternative) : Decidable (compatible order ids a) := by
  unfold compatible
  infer_instance

def total (chosen : List Alternative) : Nat :=
  chosen.foldl (fun cost a => cost + a.cost) 0

/-- All constraints are evaluated on the original instance. In particular,
the checker computes the selected alternatives from group/choice incidence,
not from any expanded constraint list supplied by the optimizer. -/
def Feasible (m : Problem) (p : Plan) : Prop :=
  m.nodes.Nodup ∧ p.order.Perm m.nodes ∧
  (m.groups.map Group.key).Nodup ∧
  ((m.groups.bind Group.options).map Alternative.key).Nodup ∧
  (p.choices.map Prod.fst).Perm (m.groups.map Group.key) ∧
  (∀ g ∈ m.groups, (picked p g).length = 1) ∧
  ordered p.order m.edges ∧
  (∀ a ∈ selected m p, compatible p.order ((selected m p).map Alternative.key) a) ∧
  total (selected m p) = p.cost

instance (m : Problem) (p : Plan) : Decidable (Feasible m p) := by
  unfold Feasible
  infer_instance

end Architecture
