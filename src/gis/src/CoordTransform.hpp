#pragma once
#ifndef lp_coordtransform_h
#define lp_coordtransform_h

#include"Coordinate.hpp"
#include"coordref.hpp"
#include<mutex>
#include<unordered_map>


namespace lazuli {

	// Per-thread cache of cloned PJ objects. A PROJ PJ must not be used concurrently from
	// multiple threads; cloning it into a per-thread context gives each worker its own usable
	// copy so reprojection parallelizes instead of serializing on one shared PJ. Lives in
	// thread_local storage; clones/context are released when the thread exits.
	struct PerThreadProj {
		PJ_CONTEXT* ctx = nullptr;
		std::unordered_map<const PJ*, PJ*> clones;
		PerThreadProj() = default;
		PerThreadProj(const PerThreadProj&) = delete;
		PerThreadProj& operator=(const PerThreadProj&) = delete;
		~PerThreadProj() {
			for (auto& kv : clones) if (kv.second) proj_destroy(kv.second);
			if (ctx) proj_context_destroy(ctx);
		}
		PJ* cloneFor(const PJ* orig) {
			if (!ctx) ctx = proj_context_create();
			PJ*& c = clones[orig];
			if (!c) {
				// ISSUE-018: guard first-time proj_clone(ctx, orig) across threads;
				// paid once per (thread, source PJ) pair.
				static std::mutex cloneMut;
				std::lock_guard<std::mutex> lock(cloneMut);
				c = proj_clone(ctx, orig);
			}
			return c;
		}
	};

	class CoordTransform {
	public:
		friend class CoordTransformFactory;

		PJ* getPtr();
		const PJ* getPtr() const;

		const SharedPJ& getSharedPtr() const;

		//T should be a class with member doubles x and y for transformXY, and member doubles x, y, and z for transformXYZ
		template<class T>
		void transformXY(std::vector<T>& points, size_t startIdx = 0) const;

		//This will reproject x/y and do unit conversion on z. It will never do unit conversion if either units are unknown
		template<class T>
		void transformXYZ(std::vector<T>& points, size_t startIdx = 0) const;

		CoordXY transformSingleXY(coord_t x, coord_t y) const;

		const CoordRef& src() const;
		const CoordRef& dst() const;

	private:
		SharedPJ _tr;
		LinearUnitConverter _conv;
		bool _needZConv;
		bool _needXYConv;
		CoordRef _src;
		CoordRef _dst;

		CoordTransform() : _tr(nullptr), _conv(), _needZConv(false), _needXYConv(false), _src(), _dst() {}
		CoordTransform(const CoordRef& src, const CoordRef& dst);
	};

	class CoordTransformFactory {
	public:
        static const CoordTransform& getTransform(const CoordRef& src, const CoordRef& dst);
	private:
        using CoordRefPair = std::pair<CoordRef, CoordRef>;
		class CoordRefPairHasher {
		public:
			size_t operator()(const CoordRefPair& p) const;
		};
        class CoordRefPairEqual {
		public:
			bool operator()(const CoordRefPair& a, const CoordRefPair& b) const;
        };
        static std::unordered_map<CoordRefPair, std::unique_ptr<CoordTransform>, CoordRefPairHasher, CoordRefPairEqual> _cache;
        static std::shared_mutex _mut;
	};

	template<class T>
	inline void CoordTransform::transformXY(std::vector<T>& points, size_t startIdx) const {
		if (!_tr) {
			return;
		}
		if (_needXYConv) {
			// CoordTransformFactory hands the same cached CoordTransform (and thus the same PJ)
			// to every worker thread. A PJ is not safe for concurrent use, so PROJ serializes
			// proj_trans_* calls on a shared PJ internally — which made this the dominant
			// scaling bottleneck during point processing (per-point reprojection of billions of
			// points across all threads funnelled through one PJ). Give each thread its own
			// cloned PJ in its own context; clones are cached per (thread, source PJ) so the
			// proj_clone cost is paid once per thread, not per call.
			thread_local PerThreadProj tls;
			PJ* tr = tls.cloneFor(_tr.get());
			proj_trans_generic(tr, PJ_FWD,
				&(points[startIdx].x), sizeof(T), points.size() - startIdx,
				&(points[startIdx].y), sizeof(T), points.size() - startIdx,
				nullptr, 0, 0,
				nullptr, 0, 0);
		}
	}

	template<class T>
	inline void CoordTransform::transformXYZ(std::vector<T>& points, size_t startIdx) const {
		if (!points.size()) {
			return;
		}
		//the caching here kind of sucks; potentially a place to optimize if necessary
		if (_needXYConv) {
			transformXY(points, startIdx);
		}
		if (_needZConv) {
			_conv.convertManyInPlace(&points[startIdx].z, points.size() - startIdx, sizeof(T));
		}
	}
}

#endif