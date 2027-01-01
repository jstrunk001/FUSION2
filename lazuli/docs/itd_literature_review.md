# Individual Tree Detection from Airborne LiDAR — State of the Art

*Targeted at an engineer implementing or selecting ITD methods for operational forestry.*

---

## 1. Problem framing

Individual Tree Detection (ITD, also "ITC" for *crown*) covers two related tasks:

1. **Detection** — locate one point per tree (typically the apex). Output: tree-top coordinates + height.
2. **Segmentation (ITS / ITCS)** — assign every return / every CHM pixel to a tree instance. Output: a label image or per-point label.

Most operational pipelines need both: detection seeds a segmentation. Downstream products (DBH, species, biomass) all depend on the per-tree partition being approximately right.

Three structural realities drive method choice:

- **Pulse density.** Sparse ALS (≤10 pts/m², common at state/regional scale) limits what's recoverable in the subcanopy regardless of algorithm. Dense ALS (30–100+ pts/m²) and ULS (drone) open up point-cloud-native methods.
- **Canopy type.** Conifer-dominated, single-storied stands have clear apices and reward simple methods. Closed-canopy broadleaf, leaf-on, multi-storied stands defeat CHM methods and stress even SOTA learned models.
- **Generalization scope.** A model tuned for one acquisition rarely transfers cleanly across sensors, leaf-on/off, and ecoregions without retraining or domain adaptation.

---

## 2. Algorithmic families

### 2.1 CHM-raster methods (classical)

Work entirely on a rasterized canopy height model. The CHM is built from the normalized point cloud (height above ground), typically at 0.25–1.0 m resolution, with pit-filling to remove "data pits" inside crowns.

| Algorithm | Core idea | Notes |
|---|---|---|
| **Local maxima with fixed window** | Slide a window of size *w*, keep pixels that are the max | Simple, ubiquitous, but *w* is a single tradeoff knob |
| **Variable-window local maxima** (Popescu & Wynne 2004) | Window size scales with height via a regression | The standard improvement; window function must be calibrated to species/region |
| **Marker-controlled watershed** | Local maxima as markers, watershed on inverted CHM | Produces crown polygons; oversegments noisy CHMs |
| **Dalponte & Coomes 2016 region growing** | Seed at LMs, grow under decreasing-height + max-distance constraints | Default in `lidR::itcSegment`; robust for conifer ALS |
| **Silva et al. 2016** | LMs + Voronoi-bounded growing constrained by % of tree height | Good for sparse data; few parameters |

**When this family is right:** sparse-to-moderate ALS, conifer or open broadleaf, large area, need explainable parameters. Still the operational default in many national/regional inventory workflows.

**Hard limits:** CHM is a 2.5D projection — suppressed/intermediate trees under dominant crowns simply are not in the raster. Pit-filling artifacts directly become false positives or merges. Variable-window calibration is regional.

### 2.2 Point-cloud-native, non-learning

Operate on the 3D normalized point cloud directly.

| Algorithm | Core idea | Notes |
|---|---|---|
| **Li et al. 2012** | Top-down: tallest unassigned point seeds a tree, grow by horizontal-distance threshold | Reference baseline for 3D ITS; available in `lidR::li2012`. Sensitive to the distance threshold |
| **Layer stacking** (Ayrey et al. 2017) | Slice the cloud into vertical layers, detect 2D clusters per layer, link across layers | Recovers subcanopy trees CHM methods miss; expensive |
| **Mean-shift / adaptive mean-shift (AMS3D)** | Cluster modes in (x, y, z) feature space, bandwidth varies with height | Good for variable crown sizes; bandwidth tuning is the whole game |
| **Graph-cut / normalized cut** | Build neighborhood graph, partition under crown-shape priors | Strong on overlapping crowns; computationally heavier |
| **Comparative shortest-path / superpoint** (newer) | Compute geodesics on the cloud graph, basins are crowns | Used in some ULS/TLS pipelines |

**When this family is right:** dense ALS or ULS where you want to recover the lower canopy without committing to a learned model. Reasonable middle ground if you have no labels.

### 2.3 Deep learning — raster

CNNs and instance-segmentation networks operating on CHMs or CHM+RGB stacks.

| Approach | Backbone | Notes |
|---|---|---|
| **DeepForest** (Weinstein et al.) | RetinaNet → newer detectors | Originally RGB; LiDAR-CHM variants exist. Bounding-box output, not pixel masks |
| **Mask R-CNN / Cascade Mask R-CNN on CHM** | ResNet-FPN | Pixel-level crown masks; needs labeled crown polygons |
| **U-Net / nnU-Net semantic seg + post-hoc instances** | U-Net variants | Common in research; instance extraction is a watershed step |
| **YOLOv8/v9 segmentation on CHM tiles** | DarkNet/CSP | Fast inference, easy to deploy, decent on conifer ALS |

**When this is right:** you have CHM-quality labels at scale and need throughput. The ceiling is still the CHM — these methods do not see what CHM does not see.

### 2.4 Deep learning — 3D point clouds

This is where the field is moving fastest. Models operate on the raw normalized point cloud and output per-point instance labels.

| Method | Backbone | Status |
|---|---|---|
| **PointNet / PointNet++** | MLP on point sets | Reference but largely superseded |
| **KPConv** | Kernel point convolutions | Strong baseline, used in ForAINet |
| **Sparse-conv (MinkowskiNet, SpConv)** | 3D sparse CNN on voxelized cloud | Memory-efficient on large clouds |
| **Point Transformer v2/v3** | Self-attention on local neighborhoods | Current high-water mark for semantic seg on point clouds |
| **TreeLearn** (Henrich et al. 2023) | PointGroup-style instance seg on cloud | Open source, focused on ULS/forestry, trained on FOR-instance |
| **ForAINet** (Xiang et al. 2023/24) | KPConv + offset prediction for instances | Open source, multi-platform |
| **SegmentAnyTree** (Wielgosz et al. 2024) | SAM-inspired, promptable point segmentation, sensor-agnostic | Currently the most generalizable across ALS/ULS/TLS without retraining |

**When this is right:** dense ALS, ULS, or mixed-platform projects where subcanopy recovery and broadleaf performance matter, and you can afford GPU inference (or offline batch). SegmentAnyTree-class models have largely closed the cross-sensor gap that killed earlier learned methods in production.

### 2.5 Hybrid / pragmatic

Common production pattern: **CHM-based seeding → 3D refinement.** Use a calibrated variable-window detector to get tree-top candidates, then assign points to seeds with a learned or rule-based 3D step. Cheap, parallelizes by tile, often within a few percent of pure 3D learned methods on conifer ALS at a fraction of the cost.

---

## 3. Libraries and tools

### 3.1 Open-source — point cloud handling

| Library | Language | Use in ITD pipeline |
|---|---|---|
| **PDAL** | C++ (Python bindings) | Read/write LAS/LAZ/COPC, ground filter, normalization, tiling. Composable filter pipelines. The right base for a C++ tool |
| **lidR** | R | The most complete classical ITD toolbox: `find_trees`, `segment_trees`, multiple algorithms (Dalponte, Li, Silva, Watershed). Excellent for prototyping and comparison |
| **laspy / pylas** | Python | LAS I/O, lighter than PDAL bindings |
| **Open3D** | C++/Python | Visualization, basic point processing, ML utilities |
| **CloudCompare** | C++ GUI | Manual QA, label review, ground-truth crown delineation |
| **whitebox-tools** | Rust (CLI + bindings) | CHM generation, pit-filling, watershed; fast |
| **FUSION / LASTools (`lasclip`, `lascanopy`)** | Win/CLI | Long-standing forestry CHM and metric tools |

### 3.2 Open-source — learned ITD

| Repo | What it gives you | Caveats |
|---|---|---|
| **TreeLearn** (github.com/ecker-lab/TreeLearn) | Trained weights + training code, point-cloud instance seg | Trained primarily on FOR-instance ULS; ALS transfer needs care |
| **ForAINet** | Multi-platform instance segmentation | Training pipeline is more involved |
| **SegmentAnyTree** | Promptable, cross-sensor segmentation | Newest; check license and pretrained weight availability |
| **DeepForest** | RGB tree-crown detection with simple Python API | Bounding boxes, not full crown masks; raster-based |
| **NeonTreeEvaluation** | Benchmark + baselines | Evaluation harness, not a deployable model |
| **3DFin / treeiso / FSCT** | TLS/ULS-focused tree isolation pipelines | Mostly not ALS-grade; useful for plot-scale work |

### 3.3 Frameworks behind learned methods

- **PyTorch** + **PyTorch Geometric** or **torch-points3d** — most learned methods build on these.
- **MinkowskiEngine** / **SpConv** / **torchsparse** — sparse 3D convolutions.
- **Open3D-ML** — wraps several point-cloud models with a uniform API.
- **MMDetection3D** — instance/object detection in 3D, growing forestry use.

### 3.4 Benchmarks and labeled data

- **FOR-instance** (Puliti et al. 2023) — multi-site, multi-platform instance-segmentation benchmark; current evaluation standard for learned ITD.
- **NeonTreeEvaluation** — NEON sites, RGB + ALS.
- **Wytham Woods** (Calders et al.) — TLS-heavy but well-known.
- **NEWFOR** — older European ALS benchmark.

Labeled ALS data at scale is still the field's bottleneck — most "SOTA" numbers are reported on a handful of sites.

---

## 4. Implementation tradeoffs

### 4.1 Compute and memory

- **CHM raster methods** are bandwidth-bound, not compute-bound. A national-scale run is a tiled embarrassingly-parallel job; a single CPU core processes a 1 km² tile in seconds once the CHM exists.
- **Classical 3D methods** (Li 2012, mean-shift) scale roughly *O(n log n)* to *O(n²)* in points per tile. Tile size must balance edge artifacts (small tiles oversegment trees on tile borders) against memory (large tiles blow RAM at high pulse density).
- **Learned 3D methods** need a GPU at inference time for any practical throughput. Memory is the binding constraint — a Point Transformer over a 1 ha block at 50 pts/m² is several million points; you either voxelize, subsample, or use sparse-conv. Most published models cap per-block point counts (e.g., 1e5–1e6) and tile spatially.
- **Tile-edge handling** is the unglamorous core engineering problem in either family. Buffer your tiles (typically 10–20 m), detect inside the core only, deduplicate stems across seams by spatial proximity. Lazuli-style pipelines that already do tiled processing inherit the right structure here.

### 4.2 Parameters vs. labels

- Classical methods have a few interpretable knobs (window function, growing threshold, minimum height) that you calibrate against a few hundred field-measured stems per forest type. Cheap to re-tune.
- Learned methods replace knobs with data. The cost moves from "find the right threshold" to "label enough crowns" (or "find a pretrained model that transfers"). A site-specific Mask R-CNN can need ~1000+ labeled crowns to beat a well-tuned CHM method; foundation-style models reduce this but don't eliminate it.

### 4.3 Generalization

- **Classical methods** generalize *predictably*: they fail in known ways (broadleaf merging, suppressed-tree omission) but they fail the same way everywhere. This is operationally valuable.
- **Learned methods** generalize *unpredictably* across sensors and ecoregions. A model trained on Scandinavian ULS may silently degrade on Idaho mixed conifer ALS. Always validate against a held-out site from your target domain before trusting a pretrained model.
- **SegmentAnyTree-class** models are explicitly designed to be sensor- and density-agnostic; this is the first generation where cross-domain transfer is plausible without retraining, but it's not a silver bullet — pulse-density invariance still degrades below ~10 pts/m².

### 4.4 Accuracy ceilings

Published F1 numbers, roughly:

| Stand type | CHM methods | Classical 3D | Learned 3D |
|---|---|---|---|
| Conifer, dense ALS | 0.80–0.90 | 0.80–0.90 | 0.85–0.92 |
| Conifer, sparse ALS | 0.70–0.85 | 0.70–0.85 | 0.75–0.85 |
| Mixed / broadleaf, leaf-on | 0.40–0.65 | 0.50–0.70 | 0.65–0.80 |
| Multi-storied subcanopy recovery | 0.20–0.40 | 0.40–0.60 | 0.55–0.75 |

These are ranges across the literature on benchmark sites; site-specific numbers vary widely. The headline: learned 3D methods help most exactly where classical methods fail (broadleaf, subcanopy), and help least where classical methods already work well (open conifer).

### 4.5 Validation pitfalls

- **Matching metric matters more than the F1 itself.** A 1 m search-radius match versus 2 m versus IoU-based matching changes reported F1 by 0.05–0.15 on the same data.
- **Stem maps as ground truth have their own errors** (~0.5–1.5 m horizontal). At dense planting, this alone caps achievable F1.
- **Reference data bias.** Many benchmarks overrepresent dominant trees; reported numbers overstate subcanopy performance.
- **Tile-edge double counts** inflate detection counts and depress matched F1 if not handled.

### 4.6 Deployment considerations for a C++/operational tool

- PDAL is the natural base layer for I/O, ground filtering, normalization, and the CHM build.
- For classical detection, the algorithms are short to implement directly in C++ against a kd-tree (PCL, nanoflann) — Li 2012 is ~200 lines, variable-window LM is less. The advantage is full control over tile boundaries, multithreading, and integration with your existing per-tile workflow.
- For learned methods, the production pattern is to keep training in PyTorch but export to **ONNX** or **TorchScript** and call from C++ via **ONNX Runtime** or **libtorch**. SegmentAnyTree-class models are the right first target since they reduce per-deployment retraining.
- Per-tile output should be tree-top points (.las/.gpkg) and optional crown polygons (.gpkg). Keep the seam-deduplication step in the framework, not in the algorithm — that way you can swap algorithms without re-engineering the post-processing.

---

## 5. Recommendations by scenario

| Scenario | Recommended approach |
|---|---|
| Regional/state ALS, ≤10 pts/m², conifer-dominated, need explainability | Variable-window LM + Dalponte/Silva region growing. Lives entirely in PDAL + classical code |
| Project-scale ULS (drone), 50+ pts/m², mixed structure | TreeLearn or SegmentAnyTree, fine-tuned on a small local label set; fall back to Li 2012 for unlabeled regions |
| Mixed broadleaf, leaf-on, dense ALS | Learned 3D (SegmentAnyTree as starting point), validate aggressively against field plots |
| Operational pipeline, must run unattended at scale | Hybrid: classical CHM seeding + 3D refinement (rule-based or small learned model). Predictable failure modes |
| Research / one-off analysis | Use `lidR` to compare three or four classical methods, then decide if a learned method is worth the labeling investment |

---

## 6. Open problems worth tracking

1. **Sub-10 pts/m² subcanopy recovery.** Physics-limited as much as algorithm-limited; unlikely to be fully solved without sensor changes (single-photon, Geiger-mode, multispectral lidar).
2. **Cross-acquisition transfer** for learned models without per-site retraining. SegmentAnyTree-class is the current bet.
3. **End-to-end pipelines** that go from raw cloud to species + DBH + biomass per detected tree in one trained model, rather than a chain of independent steps.
4. **Evaluation standards.** The community needs a matching protocol everyone uses, or cross-paper F1 comparisons will keep being noisy.
5. **Closed-canopy leaf-on broadleaf** remains the hardest stand type; no method exceeds ~0.7 F1 reliably.

---

## 7. Key references

- Popescu & Wynne 2004 — variable-window local maxima.
- Li et al. 2012 — top-down 3D region growing.
- Dalponte & Coomes 2016 — region-growing crown segmentation.
- Silva et al. 2016 — Voronoi-bounded growing.
- Ayrey et al. 2017 — layer stacking.
- Weinstein et al. 2019+ — DeepForest.
- Puliti et al. 2023 — FOR-instance benchmark.
- Henrich et al. 2023 — TreeLearn.
- Xiang et al. 2023/24 — ForAINet.
- Wielgosz et al. 2024 — SegmentAnyTree.
- Roussel et al. — `lidR` package and methodology papers.
