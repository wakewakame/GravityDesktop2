/*

これはデスクトップになりすますウィンドウを生成するコンポーネントです。

*/

#pragma once

#include "utils/types.h"
#include "components/root_component.h"
#include "desktop/capture.h"
#include "hook.h"

// Windows 8 以降の ex-style。古い SDK で未定義の場合に備える。
#ifndef WS_EX_NOREDIRECTIONBITMAP
#define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif

namespace gd
{
	class FakeDesktopComponent : public RootComponent
	{
	public:
		struct DesktopHwnds
		{
			HWND listview = NULL;                 // デスクトップのアイコンを表示するウィンドウハンドル
			HWND wallpaper = NULL;                // デスクトップの壁紙を表示するウィンドウハンドル
			std::vector<HWND> taskbars;           // 各モニターのタスクバーのウィンドウハンドル
		};

		virtual ~FakeDesktopComponent() {
			/*
			メモ
			以下の処理は終了時に絶対に呼ばれてほしいので、Component::exit関数に移動させてはいけない。
			*/

			// フックを外す
			removeHook();

			// 透明化したアイコンのウィンドウ（新旧でハンドルが異なる）を不透明に戻す
			if (NULL != hiddenIconWindow) show(hiddenIconWindow);
		}

		DWORD getWindowStyle() const override final { return WS_POPUP | WS_CHILD; }

		// Windows 11 24H2 以降の "raised desktop" レイアウトかどうかを判定する。
		// Progman に WS_EX_NOREDIRECTIONBITMAP が付いていれば新レイアウト（アイコンは
		// Progman 直下の WS_EX_LAYERED 子、壁紙は Progman 直下の WorkerW）。付いていなければ
		// 従来レイアウト（Win10 等。アイコン/壁紙は別のトップレベル WorkerW）。
		static bool isRaisedDesktopLayout()
		{
			HWND progman = FindWindow(L"Progman", NULL);
			if (NULL == progman) return false;
			return (GetWindowLongPtr(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
		}

		// 新レイアウトではアイコンの裏に描くために生成時から WS_EX_LAYERED が必要
		// （後から付与すると合成されない）。従来レイアウトでは不要。
		DWORD getWindowExStyle() const override final
		{
			return isRaisedDesktopLayout() ? WS_EX_LAYERED : 0;
		}

		void update(float elapsedTime, const gd::Mouse& mouse, const gd::Keyboard& keyboard) override
		{
			RootComponent::update(elapsedTime, mouse, keyboard);
			if (!firstUpdate) return;

			firstUpdate = false;

			HWND hWnd = getHwnd();

			// デスクトップのウィンドウハンドルを取得する
			auto desktopHwnds_ = getDesktopHwnd();
			if (desktopHwnds_.isErr || desktopHwnds_.isNone)
			{
				Windows::error(desktopHwnds_.description);
				closeWindow();
				return;
			}

			desktopHwnds = desktopHwnds_;

			// 多重起動のチェック（名前付きミューテックス）
			static HANDLE instanceMutex = CreateMutex(NULL, TRUE, L"GravityDesktop2_SingleInstance");
			if (NULL != instanceMutex && ERROR_ALREADY_EXISTS == GetLastError())
			{
				Windows::error(L"既に起動しています");
				closeWindow();
				return;
			}

			HWND progman = FindWindow(L"Progman", NULL);
			HWND wallpaper = desktopHwnds.value.wallpaper;           // 壁紙を描く WorkerW

			// ウィンドウの位置とサイズを壁紙ウィンドウに合わせる（新旧共通）
			const int dpiA = 96;
			const int dpiB = GetDpiForWindow(wallpaper);
			RECT rc; GetClientRect(wallpaper, &rc);
			const SIZE sz{ (rc.right - rc.left) * dpiB / dpiA, (rc.bottom - rc.top) * dpiB / dpiA };

			if (isRaisedDesktopLayout())
			{
				// 【新レイアウト: Windows 11 24H2(build 26100+)】
				// 自前の WS_EX_LAYERED 子ウィンドウを Progman 直下に置き、SHELLDLL_DefView の
				// 下・壁紙 WorkerW の上に z-order する（Microsoft 公式回答 / Lively issue #2074）。
				// ウィンドウは getWindowExStyle() により生成時から WS_EX_LAYERED になっている。
				HWND defView = GetParent(desktopHwnds.value.listview);   // SHELLDLL_DefView

				// 1) Progman 直下へ再ペアレントし、子ウィンドウにする
				SetParent(hWnd, progman);
				LONG_PTR style = GetWindowLongPtr(hWnd, GWL_STYLE);
				SetWindowLongPtr(hWnd, GWL_STYLE, (style & ~WS_POPUP) | WS_CHILD);

				// 2) サイズを合わせる
				SetWindowPos(hWnd, NULL, 0, 0, sz.cx, sz.cy, SWP_NOZORDER | SWP_NOACTIVATE);
				setSize(sz.cx, sz.cy);

				// 3) 最終状態(再ペアレント済み・レイヤード)になったのでスワップチェーンを
				//    作り直す。これをしないと描画が合成されない。
				recreateSwapChain();

				// 4) z-order: 自分を SHELLDLL_DefView の真下に、壁紙 WorkerW を自分の真下にする
				SetWindowPos(hWnd, defView, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
				SetWindowPos(wallpaper, hWnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

				// 隠す対象は SHELLDLL_DefView（アイコン）
				hiddenIconWindow = defView;
			}
			else
			{
				// 【従来レイアウト: Windows 10 等】
				// 壁紙の WorkerW に再ペアレントして最背面に置く（従来どおりの実績ある方式）。
				// この経路ではウィンドウは非レイヤードで、スワップチェーンの作り直しも不要。
				SetParent(hWnd, wallpaper);
				SetWindowPos(hWnd, HWND_BOTTOM, 0, 0, sz.cx, sz.cy, 0);
				setSize(sz.cx, sz.cy);

				// 隠す対象はアイコンの祖先ウィンドウ（アイコン専用 WorkerW）
				hiddenIconWindow = GetAncestor(desktopHwnds.value.listview, GA_ROOTOWNER);
			}

			// 実際のデスクトップアイコンを透明にして隠す
			hide(hiddenIconWindow);

			// 壁紙ウィンドウにキーイベントやマウスイベントが届くようにする
			EnableWindow(wallpaper, TRUE);

			// 壁紙ウィンドウへのマウス・キーイベントをフックして自分へ転送する
			if (insertHook(wallpaper, hWnd))
			{
				Windows::error(L"デスクトップのフックに失敗しました。");
				closeWindow();
				return;
			}
		}

		// デスクトップのウィンドウハンドルを取得する
		static Result<DesktopHwnds> getDesktopHwnd()
		{
			DesktopHwnds result;

			/*
			メモ
			Windowsのデスクトップは「壁紙」と「アイコン」がそれぞれ別のウィンドウ
			に表示されるとき(状態Aとする)と、1つのウィンドウにまとめて表示される
			とき(状態Bとする)の2パターンある。今回の重力デスクトップでは、アイコン
			はアイコンでキャプチャし、壁紙は壁紙でキャプチャしたいので、状態Aの必
			要がある。以下は状態Bを状態Aに変更するための処理である。

			参考元: https://www.codeproject.com/articles/856020/draw-behind-desktop-icons-in-windows-plus
			*/

			HWND Progman = FindWindow(L"Progman", NULL);
			if (NULL == Progman) return Result<DesktopHwnds>::Err(L"Progmanのウィンドウハンドル取得に失敗しました。");

			// 壁紙とアイコンを別ウィンドウに分離させるためのメッセージ。
			// 古い Windows ではこれで壁紙用の WorkerW が作られるが、新しい Windows 11
			// (build 26100+) では SHELLDLL_DefView は Progman 直下のままで分離されない。
			// どちらでも続行できるよう、戻り値は見ずに送るだけにする。
			SendMessageTimeout(Progman, 0x052C, 0, 0, 0x0, 10000, NULL);

			// SHELLDLL_DefView（アイコンを表示するウィンドウ）を探す。レイアウトにより
			// 位置が異なるため2パターンを順に試す:
			//   (1) いずれかのトップレベル WorkerW の子（古いレイアウト）
			//   (2) Progman の直下（新しい Windows 11 のレイアウト）
			HWND SHELLDLL_DefView = NULL;
			HWND defViewHost = NULL;   // SHELLDLL_DefView の親（壁紙 WorkerW を探す基準）
			HWND WorkerW = NULL;
			while (NULL != (WorkerW = FindWindowEx(NULL, WorkerW, L"WorkerW", NULL)))
			{
				SHELLDLL_DefView = FindWindowEx(WorkerW, NULL, L"SHELLDLL_DefView", NULL);
				if (NULL != SHELLDLL_DefView) { defViewHost = WorkerW; break; }
			}
			if (NULL == SHELLDLL_DefView)
			{
				SHELLDLL_DefView = FindWindowEx(Progman, NULL, L"SHELLDLL_DefView", NULL);
				defViewHost = Progman;
			}
			if (NULL == SHELLDLL_DefView)
			{
				return Result<DesktopHwnds>::Err(L"デスクトップのウィンドウハンドルの取得に失敗しました。");
			}

			// デスクトップのアイコンを表示するListViewのハンドル取得
			result.listview = FindWindowEx(SHELLDLL_DefView, NULL, L"SysListView32", NULL);
			if (NULL == result.listview)
			{
				return Result<DesktopHwnds>::Err(L"デスクトップのListViewのハンドルの取得に失敗しました。");
			}

			// デスクトップの壁紙を表示するウィンドウハンドルの取得
			if (defViewHost == Progman)
			{
				// 新しいレイアウト: 壁紙は Progman 直下の WorkerW
				result.wallpaper = FindWindowEx(Progman, NULL, L"WorkerW", NULL);
			}
			else
			{
				// 古いレイアウト: 親が Progman のトップレベル WorkerW が壁紙
				result.wallpaper = NULL;
				while (NULL != (result.wallpaper = FindWindowEx(NULL, result.wallpaper, L"WorkerW", NULL)))
				{
					if (GetParent(result.wallpaper) == Progman) break;
				}
			}
			if (NULL == result.wallpaper)
			{
				return Result<DesktopHwnds>::Err(L"壁紙のウィンドウハンドルの取得に失敗しました。");
			}

			// 全てのタスクバーのウィンドウハンドルを取得
			HWND buf = NULL;
			// メインモニターのタスクバーを取得
			while (NULL != (buf = FindWindowEx(NULL, buf, L"Shell_TrayWnd", NULL)))
			{
				result.taskbars.push_back(buf);
			}
			// サブモニターのタスクバーを取得
			buf = NULL;
			while (NULL != (buf = FindWindowEx(NULL, buf, L"Shell_SecondaryTrayWnd", NULL)))
			{
				result.taskbars.push_back(buf);
			}

			return Result<DesktopHwnds>::Ok(result);
		}

	private:
		Result<DesktopHwnds> desktopHwnds;
		bool firstUpdate = true;
		HWND hiddenIconWindow = NULL;   // 透明化したアイコンのウィンドウ（終了時に復元する）

		/**
		 * ウィンドウを透明にする
		 * @param 透明にするウィンドウのハンドル
		 * @return 成功するとtrue、失敗するとfalseが返る
		 */
		bool hide(HWND hwnd) {
			LONG_PTR style = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
			if (0 == style) return false;
			SetLastError(0);
			SetWindowLongPtr(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
			if (0 != GetLastError()) return false;
			if (0 == SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA)) return false;
			return true;
		}

		/**
		 * ウィンドウを不透明にする
		 * @param 不透明にするウィンドウのハンドル
		 * @return 成功するとtrue、失敗するとfalseが返る
		 */
		bool show(HWND hwnd) {
			LONG_PTR style = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
			if (0 == style) return false;
			SetLastError(0);
			SetWindowLongPtr(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
			if (0 != GetLastError()) return false;
			if (0 == SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)) return false;
			return true;
		}
	};
};
