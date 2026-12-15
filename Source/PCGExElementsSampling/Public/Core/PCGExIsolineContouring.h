// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

/** Isolines of a scalar sampled on a lattice: the levels, the cell classification and the line stitching. Plain data in,
 *  plain data out: nothing here knows a surface or a UObject. */
namespace PCGExIsolines
{
	/** Storage of one lattice sample. */
	using FValue = float;

	/** Hard caps. Going over one is reported to the caller, never clamped. */
	inline constexpr int32 MaxLevels = 1 << 20;
	inline constexpr int64 MaxLatticeNodes = 1ll << 26;
	inline constexpr int64 MaxSegments = 1ll << 28;

	/** The values to draw lines at: ascending, unique, finite. An Init that fails leaves the set empty. */
	class PCGEXELEMENTSSAMPLING_API FLevelSet
	{
	public:
		/** InStart + K * InIncrement up to InEnd included, each computed from K. With InEnd below InStart, K runs
		 *  downward. False for a non-finite input, an increment that is not above 0, or more than MaxLevels levels. */
		bool InitRange(double InStart, double InEnd, double InIncrement);

		/** Sorted and de-duplicated; non-finite values are skipped. False for more than MaxLevels levels. */
		bool InitList(TConstArrayView<double> InValues);

		/** Every InOffset + K * InIncrement inside [InMin, InMax]: the levels do not depend on the range, only which of
		 *  them are kept. Empty when the range is inverted. False as InitRange. */
		bool InitAutoIncrement(double InOffset, double InIncrement, double InMin, double InMax);

		/** InCount levels evenly spread strictly inside [InMin, InMax]. Empty when the range has no inside. False for a
		 *  count outside [1, MaxLevels] or a non-finite range. */
		bool InitAutoCount(int32 InCount, double InMin, double InMax);

		void Reset();

		int32 Num() const { return Levels.Num(); }
		double operator[](const int32 InIndex) const { return Levels[InIndex]; }
		TConstArrayView<double> GetLevels() const { return Levels; }

		/** Whether level InIndex is a multiple of InEvery, counted from the anchor of a uniform set (the range's start, the
		 *  auto offset, the first auto-count level) or from the first value of a list. */
		bool IsMajor(int32 InIndex, int32 InEvery) const;

		/** Uniform sets: level InIndex is GetAnchor() + (GetFirstStep() + InIndex) * GetIncrement(). */
		bool IsUniform() const { return bUniform; }
		double GetAnchor() const { return Anchor; }
		double GetIncrement() const { return Increment; }
		int64 GetFirstStep() const { return FirstStep; }

	private:
		TArray<double> Levels;
		bool bUniform = false;
		double Anchor = 0;
		double Increment = 0;
		int64 FirstStep = 0;

		bool InitUniform(double InAnchor, double InIncrement, int64 InFirstStep, int64 InLastStep);
	};

	/** Scalar samples on a lattice. Nodes are row-major: node (I, J) has flat index J * NumU + I. */
	struct PCGEXELEMENTSSAMPLING_API FLattice
	{
		int32 NumU = 0;
		int32 NumV = 0;

		/** Subtracted from every stored value, and from the levels, so FValue keeps its precision far from zero. */
		double Bias = 0;

		/** World index of node (0, 0). Vertices come out offset by it, so two lattices that hold the same world nodes give
		 *  the same vertex for the same crossing, to the bit. */
		FIntPoint Origin = FIntPoint::ZeroValue;

		TArray<FValue> Values;

		/** 1 where the sample exists, one byte per node so blocks of nodes can be written from several threads. A cell with
		 *  a missing corner emits nothing. */
		TArray<uint8> Valid;

		/** Optional, one entry per row of cells: only cells [X, Y) of that row are contoured. Empty contours every cell.
		 *  Two lattices that share nodes and split their cells this way draw each line piece once. */
		TArray<FIntPoint> RowSpans;

		/** Every sample starts missing, with no row spans and no origin. False below 2 nodes on an axis or above
		 *  MaxLatticeNodes. */
		bool Init(int32 InNumU, int32 InNumV, double InBias = 0);

		int32 NumNodes() const { return NumU * NumV; }
		int32 GetNode(const int32 InI, const int32 InJ) const { return InJ * NumU + InI; }

		/** A value that does not fit FValue as a finite number is stored as missing. */
		void Set(const int32 InNode, const double InValue)
		{
			const double Relative = InValue - Bias;
			const bool bFits = FMath::IsFinite(Relative) && FMath::Abs(Relative) <= TNumericLimits<FValue>::Max();
			Values[InNode] = bFits ? static_cast<FValue>(Relative) : 0;
			Valid[InNode] = bFits ? 1 : 0;
		}

		void SetMissing(const int32 InNode) { Valid[InNode] = 0; }

		/** Nodes of row InRow that a contoured cell touches, as an inclusive range. None when OutFirst > OutLast. */
		void GetContouredNodes(int32 InRow, int32& OutFirst, int32& OutLast) const;

		/** Range of the existing samples a contoured cell touches, bias added back. False when there is none. */
		bool GetValueRange(double& OutMin, double& OutMax, bool bInParallel = true) const;
	};

	struct FLine
	{
		/** Index into the level set. */
		int32 Level = 0;
		int32 FirstVertex = 0;
		int32 NumVertices = 0;

		/** A closed line does not repeat its first vertex. */
		bool bClosed = false;
	};

	/** The lines of every level. Travelling along a line, the higher side is the one where Cross(Direction, ToHigherSide)
	 *  is negative in (U, V): the left hand, seen from above, when U is +X and V is +Y. */
	struct PCGEXELEMENTSSAMPLING_API FContours
	{
		/** By level, then open lines by the lattice edge they start on, then closed lines by their lowest lattice edge:
		 *  the order does not depend on threading. An open line has 2 vertices or more, a closed one 3 or more. */
		TArray<FLine> Lines;

		/** Lattice coordinates, offset by the lattice's origin: (Origin.X + I, Origin.Y + J) is node (I, J). No two
		 *  consecutive vertices of a line coincide. */
		TArray<FVector2D> Vertices;

		void Reset() { Lines.Reset(); Vertices.Reset(); }

		TConstArrayView<FVector2D> GetVertices(const FLine& InLine) const { return MakeArrayView(Vertices.GetData() + InLine.FirstVertex, InLine.NumVertices); }

		/** Shoelace area of a closed line in lattice units: negative when its inside is the higher side. 0 for an open line. */
		double GetSignedArea(const FLine& InLine) const;
	};

	enum class EContourResult : uint8
	{
		Success,
		Cancelled,
		/** More than MaxSegments crossings: too many levels for this lattice. */
		TooManySegments,
	};

	struct FContourParams
	{
		/** Off runs everything on the calling thread; the result is the same either way. */
		bool bParallel = true;

		/** Polled between blocks of work, from any thread. */
		TFunction<bool()> ShouldCancel;
	};

	/** Marching squares over every level in one pass, then one stitch per level. A level L separates Value >= L from
	 *  Value < L, the same test for every cell, so two cells always agree on the edge they share. Saddles are split by the
	 *  mean of their four corners. Anything but Success leaves OutContours empty. */
	PCGEXELEMENTSSAMPLING_API EContourResult Contour(const FLattice& InLattice, const FLevelSet& InLevels, FContours& OutContours, const FContourParams& InParams = FContourParams());
}
