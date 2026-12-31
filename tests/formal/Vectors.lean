import Composition
open SFBuild

-- Each case is indexed by an integer. The independent C runner sees only
-- (family, index), never the expected result. Fields use little-endian digits.
def bit (n i : Nat) := n.testBit i
def bits (v : List Bool) := v.foldr (fun b n => b.toNat + 2*n) 0
def nodes := [0, 1, 2]
def target (t i : Nat) := t == 0 || bit t i
def wanted (paths : Edge) (t i : Nat) :=
  target t i || nodes.any fun j => target t j && paths i j

def pair (n : Nat) : Output :=
  (⟨bit n 0, bit n 1, (bit n 4).toNat, (bit n 5).toNat⟩,
   ⟨bit n 2, bit n 3, 0, 0⟩)

def kernelCase (n : Nat) :=
  let p := pair n
  let result := match decideReuse p.1 p.2 with
    | .error => 0
    | .reused => 1
    | .pending => 3
  let why := admission (bit n 12) (bit n 13) (!(bit n 14)) [p, pair (n / 64)]
  result + 4*reason p + 64*((if why == 0 then 2 else 0) + 4*why)

def graphCase (n : Nat) :=
  let paths := reach nodes (fun i j => bit n (3*i+j)) 2
  if nodes.any (fun i => paths i i) then 0
  else bits (nodes.map (wanted paths (n / 512)))

def planCase (n : Nat) :=
  let paths := reach nodes (fun i j => i < j && bit n (i+j-1)) 2
  let dirty := bit (n / 64)
  let pending := influenced nodes paths dirty
  let status := fun i =>
    if !(wanted paths (n / 8 % 8) i) then 15
    else if nodes.any (fun j => paths j i && dirty j) then 6
    else if pending i then 3 else 0
  (nodes.map status).foldr (fun v k => v + 16*k) 0

def projectionCase (n : Nat) :=
  let kind := n % 4
  let gen := bit n 2
  let cmp := bit n 3
  let v : Input := ⟨bit n 4, (bit n 6).toNat, (bit n 7).toNat, (bit n 8).toNat⟩
  let observe := fun mode =>
    if !gen && !(bit n 5) && kind < 2 then none else project kind gen mode v
  let same := fun mode => observe mode == project kind gen mode ⟨true,0,0,0⟩
  bits [!gen || v.present, (observe cmp).isSome, same cmp, (observe false).isSome, same false]

def workerCase (n : Nat) :=
  let a := 1 + n % 4
  let b := 1 + n / 4 % 4
  let x := n % 512 / 16 % 5
  let y := n % 512 / 80
  if x > a || y > b then 0
  else if bit n 9 then
    let reversed := pick b a y x
    if reversed == 0 then 0 else 3 - reversed
  else pick a b x y

def publicationCase (n : Nat) :=
  let slot := fun i => settle (if bit n i then some 1 else none)
    (if bit n (i+2) then some 2 else none) (bit n 4)
  (slot 0).getD 0 + 4*(slot 1).getD 0

def cacheCase (n : Nat) :=
  let ok := portable (bit n 0) (bit n 1) (bit n 2) (bit n 3)
  let r := receipt (bit n 4) (bit n 5) (bit n 6) ok (bit n 7) (bit n 8)
  bits [ok, r.1, r.2]

def historyCase (n : Nat) :=
  let old := fun i => if bit n i then some 1 else none
  let delta := fun i => if bit n (i+3) then some 2 else none
  nodes.foldr (fun i k => (merge old delta i).getD 0 + 4*k) 0

def claimCase (n : Nat) :=
  (claims (bit n 0) (bit n 1) (bit n 2)
    [(bit n 3, bit n 5), (bit n 4, bit n 6)]).toNat

def diagnosisCase (n : Nat) :=
  let d := explain (n % 5) (n / 5)
  d.1 + (if repair d.1 then 8*d.2 else 0)

def groupCase (n : Nat) :=
  let xs := (List.range 4).map fun i => n / 5^i % 5
  let why := group xs
  why + (if repair why then 8 * xs.idxOf why else 0)

def impactCase (n : Nat) :=
  let paths := reach nodes (fun i j => i < j && bit n (i+j-1)) 2
  let evidence := fun i j =>
    if !(wanted paths (n / 1024) i) || !(i == j || (bit n 9 && paths j i)) then Level.absent
    else if bit n (3+j) then .definite
    else if bit n (6+j) then .possible else .absent
  nodes.foldr (fun i k =>
    let v := match level (nodes.map (evidence i)) with
      | .absent => 0
      | .possible => 1
      | .definite => 2
    v + 4*k) 0

def nativeCase (n : Nat) :=
  let driver := n % 3
  let kind := n / 3 % 3
  let ar := n / 9 % 3
  let f := bit (n / 27)
  if !validTarget driver kind ar (f 0) then 0 else
    let units := if f 1 then [(0,2),(1,1)] else [(0,1),(1,2)]
    let order := linkInputs units (if f 0 then [3,4] else [])
    bits [true, f 2 || f 4, f 3 || f 4, driver == 1, kind == 0, ar == 1] +
      64 * order.foldr (fun i k => i + 8*k) 0

-- Two producers and one consumer. Input 3 yields the same byte as 1.
-- A missing but recoverable product changes work, not the visible result.
def traceCase (n : Nat) :=
  let x := 1 + n % 3
  let y := 1 + n / 3 % 2
  let initial : State := fun i => if i == 3 then x else if i == 4 then y else 0
  let out := schedule.foldl incremental initial
  let starts := (x != 1).toNat + (y != 1).toNat + (consumer.key out != (1,1)).toNat
  out 0 + 4*out 1 + 16*out 2 + 64*starts + 256*(x == 1 && bit (n/6) 0).toNat

def wireCase (n : Nat) :=
  let v := #[0,1,255,256,65535,65536,999999,1000000,1000001,16777216,2147483648,4294967295][n%12]!
  if n / 60 < 4 then 19
  else unpack (octet v 0) (octet v 1) (octet v 2) (octet v 3)

def cleanCase (n : Nat) :=
  let xs := [n % 3, n / 3]
  (clean xs).foldr (fun v k => v + 4*k) 0 + (if xs.contains 2 then 16 else 0)

def inflightCase (n : Nat) : Nat :=
  if n / 8 != 0 then 0 else
    match inflightValid (n % 8) with
    | some xs => 1 + xs.length
    | none => 0

def inflightCleanCase (n : Nat) : Nat :=
  if inflightCleanable (n % 8) (n / 8 % 8) then 1 else 0

def inflightWantCase (n : Nat) : Nat :=
  let mask := if n == 0 then 7 else n % 8
  1 + (mask.testBit 0).toNat + (mask.testBit 1).toNat + (mask.testBit 2).toNat

def quarantineCase (n : Nat) : Nat :=
  manifestCode (manifestAction (bit n 0) (bit n 1) (bit n 2))

def laterCase (n : Nat) : Nat :=
  let sa : Int := Int.ofNat (n % 4) - 1
  let na : Int := Int.ofNat ((n / 4) % 4) - 1
  let sb : Int := Int.ofNat ((n / 16) % 4) - 1
  let nb : Int := Int.ofNat ((n / 64) % 4) - 1
  if later (sa, na) (sb, nb) then 1 else 0

def sessionCase (n : Nat) :=
  let member := fun i => (⟨true,true,(bit n 0).toNat,(bit n i).toNat⟩,good.2)
  let fast := bit n 5
  let accepted := !fast && accept true true true [member 1, member 2]
  let (saved, provisional) := checkpoint fast accepted (bit n 3) (bit n 4)
  let value := fun i => (settle (some 1) (some (if bit n i then 1 else 2)) saved).getD 0
  let checked := value 1 == 1 && value 2 == 1
  bits [accepted, saved, saved, checked] + 16*value 1 + 64*value 2 + 256*provisional.toNat

def releaseCase (n : Nat) :=
  let keep := retainStage (bit n 0) (bit n 1)
  bits [!(bit n 0 && bit n 1), keep (bit n 2), keep (bit n 3), bit n 1]

def hostCase (n : Nat) :=
  let token := fun i => #["","a","-"," ","9","@","/",":"][i % 8]!
  let host := token n ++ token (n / 8)
  bits [validHost host, pinned host (bit n 6) (bit n 7)]

def emit (name : String) (size : Nat) (value : Nat → Nat) : IO Unit := do
  for n in [:size] do
    IO.println s!"{name} {n} {value n}"

def main : IO Unit := do
  emit "kernel" 32768 kernelCase
  emit "graph" 4096 graphCase
  emit "plan" 512 planCase
  emit "projection" 512 projectionCase
  for offset in [0,512] do
    for n in [:400] do
      if n / 16 % 5 ≤ 1 + n % 4 && n / 80 ≤ 1 + n / 4 % 4 then
        IO.println s!"worker {n+offset} {workerCase (n+offset)}"
  emit "publication" 32 publicationCase
  emit "cache" 512 cacheCase
  emit "scope" 9 (fun n => (compatible (n % 3) (n / 3)).toNat)
  emit "history" 64 historyCase
  emit "claim" 128 claimCase
  emit "diagnosis" 25 diagnosisCase
  emit "clean" 9 cleanCase
  emit "inflight" 1024 inflightCase
  emit "inflight_clean" 64 inflightCleanCase
  emit "inflight_want" 8 inflightWantCase
  emit "quarantine" 8 quarantineCase
  emit "later" 256 laterCase
  emit "session" 64 sessionCase
  emit "release" 16 releaseCase
  emit "host" 256 hostCase
  emit "group" 625 groupCase
  emit "impact" 8192 impactCase
  emit "native" 864 nativeCase
  emit "trace" 24 traceCase
  emit "wire" 300 wireCase
