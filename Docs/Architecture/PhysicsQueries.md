# 物理クエリ基盤（GR08）

## コライダーのmetadataと公開snapshot
- ColliderComponentがCollisionLayer/CollisionMask（32bit集合）、UserData（uint64値）を所有する。既定はLayer=1、Mask=全bit、UserData=0。ゲームが名前とbit割当を決め、Core/Physicsにゲーム固有名を置かない。Layer=0、複数bit、Mask=0も有効
- setterは既存SetTriggerと同じModule経由で、owner threadと登録世代/instanceを先に確認する。失敗時は旧値を保持。getterはGameThread専用の値取得。UserDataはopaqueな数値で、pointerの寿命や所有権を表さない
- BuildBroadphaseでLayer/Mask/UserData/Triggerを値コピーする。setter直後に公開済みsnapshotを書き換えず、次のpublish時に反映する。公開hitはsnapshotの時点の識別値を持つ
- 新PhysicsQueryHitに加えて旧PhysicsRaycastHit/PhysicsOverlapHitの末尾にUserDataを追加する。既存の法線方向、最近接の同距離順序、triggerを含む既定のqueryを維持する
- metadata供給とqueryの統合・solverのmask適用は段階を分ける。P2D時点ではmetadataの格納/コピー/旧hit伝搬までで、maskによるsolver制御は後続

## 過去の検証記録
- 2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った

## 統合クエリの公開入口（P4A）
- SceneQuery::ExecuteQueryはPhysicsQueryDescでRaycastClosest/All、OverlapSphere/Box/Capsule、SweepSphere/Capsuleを公開する。LayerMask、trigger方針、世代付きignore、MaxHitsなどはdescriptorのままproviderへ渡す
- CoreのIPhysicsSceneQueryProviderに非pure virtualの既定入口を追加する。未対応providerは出力を空にしてUnavailableを返し、既存実装のsource互換を維持する。SceneQueryはowner thread/接続を確認し、非Successとprovider例外では出力を空にする。例外は握り潰さず再送出する
- PhysicsModuleはreadinessを確認して公開済みBroadphaseの実ExecuteQueryへ委譲する。呼出しだけでsnapshotを更新しない。UserDataは同じsnapshotの値。旧ray/overlap入口の数値契約をこの段で変更しない
- 2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った。バッチ、solver mask、明示refreshは後続

## 同じsnapshotへのbatch（P4B）
- ExecuteBatchは要求spanと連続hit、要求順のPhysicsQueryBatchResultを受け渡す。戻り値Successはbatch全体を処理できた意味で、個別のSuccess/NoHit/InvalidArgument/IterationLimit等はResultを見る。個別失敗はHitCount=0、FirstHitはその時点のhit末尾とし、後続の要求を継続する
- SceneQueryはowner thread/接続/非空null spanを確認しproviderへ1回委譲する。未対応providerの既定はUnavailable。全体の非Successと例外は両出力を空にし、例外は再送出する。入力/両出力は非aliasで、同期実行中に有効なこと
- PhysicsModuleはreadinessを1回確認して同じ公開Broadphaseを逐次問い合わせ、ローカル候補へ詰める。全処理成功後にnoexcept swapで両出力を公開する。hitサイズの加算上限を確認し、確保例外で部分出力を公開しない。準備済み空batchはSuccess/空。暗黙refreshやsnapshotsequence変更はない
- 2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った

## 相互作用Layer/Mask（P5A）
- broadphaseのSweepEndpointに所属Layer/Maskを値コピーし、候補ペア追加前に双方の許可を要求する。端点同位置のmin優先、canonical handle順、重複除去は維持する。既定Layer1/Mask全bitなら従来と同じ候補になる
- ResolveContactsもworking proxyの同じ対称規則を接触計算より前に確認する。拒否pairはsolid押出し/Hit/trigger Beginを作らない。既存triggerの許可を撤回した場合、次stepで既存経路のEndを出す。callback中の変更は次stepのsnapshotに反映する
- クエリのLayerMaskは検索対象の所属Layerを選ぶもので、相互作用Maskではない。衝突を無効化してもLayerが検索対象なら空間クエリに返る
- 2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った

## 明示snapshot更新（P5B、S9=a）
- SceneQuery::RefreshDynamicSnapshotはGameThreadでproviderへ明示依頼する。未対応providerはUnavailable、初回固定更新前はNotReady。Physicsの固定更新中（通知配送中も含む）はNotReadyとして再入更新しない
- 現時点では全proxyを候補Broadphaseへ再構築し、完成後にnoexcept moveで公開queryだけ置換する。GR09で静的/動的分離を最適化するまで、呼出しコストは全再構築であり、自動毎frame実行はしない。構築例外で旧公開snapshotを壊さない
- freshなTransform/shape/metadataと現在の有効性をquery用に評価する。新規/無効化されたcolliderと対応Bodyも反映するが、simulation側のactive cache、working Broadphase、速度、保留impulse、PreFixedの準備位置、接触履歴、通知状態を変更しない
- GetPublishedSnapshotSequenceは最後の固定更新による公開回数を維持し、明示refreshでは増加しない。同sequence内でquery内容が変わるため、明示呼出し側は自分の検索結果cacheを無効化する。次の通常FixedTickは通常通り進行しsequenceが増える
- Broadphaseの実型がnoexcept move可能であることは独立syntaxで確認した。2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った

## 空間候補の訪問境界（P4C）
- PhysicsBroadphase::VisitProxiesInAabb / VisitProxiesAlongRayはproxy spanを入力順で同期訪問する。visitorはSuccess/NoHitで継続、その他のResultで中断する。訪問API自体のSuccessは走査完了であり幾何hitを意味しない。任意precheckは空間除外より先に呼び、NoHitで除外、その他の非Successで中断する
- context/proxy/input spanの借用を保持せず、callback中に入力領域を書き換えない。空間boundsはproxy実形状から求め、不正geometryや計算不能boundsは黙って落とさずvisitor側へ渡す。要求側の不正bounds/ray/非空null span/visitor欠落はInvalidArgument
- AABBはfloat丸めとsweepのworld相対許容より広い保守的余裕で比較する。rayは正規化しdouble slabを使い、軸ごとの丸め余裕を取る。directionの厳密0だけを平行扱いし、短い成分をepsilonで捨てない。有限長・距離0を扱う

- OBBは受理可能な軸のGram誤差1e-4によりdot判定領域と前向きboundsがずれるため、最大半径長の1e-3を候補boundsへ加算する。狭いray/AABBの境界で既存の確定hitを取り落とさない

## rayの数値安定化（GR08-RAY）
- 既存のfloat二次式で、radius1の球と円筒を2だけ外したrayが距離10000から誤hitする事例を実再現した。物理query内の球・カプセルをdoubleの直線距離と断面計算に変更し、大きな二次項同士の減算を避ける。共有Math/描画側には変更しない
- カプセルは有限円筒と両端球の候補から最小の正根を取り、内部始点は0。非zeroの微小線分を端球へ潰さず、ほぼ平行なrayにも円筒判定を残す。微小なdouble丸めだけ断面0へ丸め、明確なmissは拒否する
- 根を点の再構成までdoubleで保持し、距離を先にfloatへ丸めたことで小さい形状の中心へhit点がずれる問題も抑える。距離/点/法線の外部型はfloatのままで、最終表現の丸めは残る。同距離の選択規則は外部float距離で維持する

- Sphere/Capsuleの法線は最終float Pointから再計算せず、形状基準の局所double hitオフセットから求める。大きいworld座標で微小形状のPointが中心へ丸まっても法線を保持する。新queryの従来の保守的な尺度上限はこの修正では広げない

## クエリ集約の候補除外（P4D）
- RaycastClosest/Allはray訪問、Overlapは形状bounds、Sweepは形状boundsの始点・終点を包むAABBで候補を選ぶ。query側の許容OBB軸にも保守的paddingを適用する。floatで終点boundsを表せない巨大移動は、安全な全探索へ戻す
- proxy geometry/filter/数値尺度の確認はprecheckで空間除外より前に行う。無効な遠方proxyや、許容尺度外のproxyをNoHitへ隠さない。対象候補の未収束はIterationLimit、全出力clearを維持する。AABBで非交差が証明できる対象は反復しないので、旧全探索で無用なIterationLimitになった対象をNoHitと確定できる
- 集約順/MaxHits/UserData/法線/深さ/初期重なりはQueryProxyと共通。固定seedの混在配置7,000件（各種300件以上の確定hitを含む）を、全QueryProxy結果を独立sortする参照と照合する。確定比較の掃引反復上限は128、別途上限1の候補内未収束とAABBで証明できるmissを固定する
- 接続比較で、旧OBB rayのepsilon平行扱いが薄い箱に誤hitを出す例も確認した。物理privateのOBB rayをdouble slab/厳密0へ修正し、法線も局所double hitから決める。共有Math/描画側は変えない

- Sweep用OBBのprecheckはMath::IsValidSweepBoxを本体と共有する。float検査だけなら通るdouble Gram境界を空間除外でNoHitに隠さない。既存Mathの受理条件をそのまま抽出し、非Sweepやfilter除外の既定契約は維持する

## 旧query入口の互換adapter（P4E）
- SceneQuery/既存providerの署名は維持する。実PhysicsModuleのRaycast/Overlap3種と直接Broadphase入口は共通ExecuteQuery kernelへ転送する。未対応fake providerの既存virtual入口はそのまま使える
- 旧RaycastHitは同じdistance/point/normal/識別値を返す。同距離は大きいhandleを選ぶ。旧OverlapHitはhandle昇順、Point/Depth/識別値を保持し、Contact.Normalだけ新APIから反転して従来のquery→対象向きへ戻す
- 新旧で形状の有効条件・数値安全域を統一する。非正規直交のOBBやfloat計算の保証外の巨大形状はInvalidArgumentとして扱う。従来の有限チェックを通ったことだけで、そのような入力の数学的な結果までは保証しない
- Module/Sceneの失敗出力は空。直接BroadphaseのOverlapは従来どおり成功時だけ追記し、既存要素を消さない。互換変換用のscratch/変換配列を使うため、新規利用では直接ExecuteQueryを推奨する
- 2026-11-03にWindowsのDebugでPhysicsBroadphaseQueryTestの12ケース（ケースごとの子プロセス）を実行し、全ケースが通った

- 旧4入口は従来の無filter検索を維持し、Layer=0も返す。新APIのLayerMaskはbit集合を選ぶためLayer=0を除外する。内部kernelのfilter適用だけを切り替え、形状やproxy値は書き換えない

## G1のCapsule受入れと押出しの値契約
- SweepCapsuleは姿勢を変えずに線分＋半径を平行移動する。Boxの面・辺・角、横向きCapsule、Capsule同士の距離と外向き法線を解析値で検証する。回転中の連続衝突判定ではない
- 新OverlapCapsuleのDepthは非負の接触深さ、Normalは対象からqueryを押し出す向き。旧OverlapCapsuleのContact.Normalは逆向きなので、旧結果からquery側へ補正を与える場合は -Contact.Normal * Depth と読む
- Sweepの初期接触/重なりを報告するときはDistance=0、bStartPenetrating=true、Depthはその時点の接触深さ。接触だけならDepth=0でもflagはtrueになる。bReportStartOverlap=falseはその対象の初期重なりをNoHitにする。OverlapのbStartPenetratingは掃引専用flagなので設定しない
- 垂直Capsule対Boxの面への0.25侵入、接触0、対称な内部配置1.5、および対Sphere/Capsuleの0.25侵入で深さと法線符号を固定する。対称配置は複数の押出し方向が成立し、既存規則で-Xを選ぶ
- 特に線分がBox内部を横切る深い重なりのDepthは既存接触計算の近似を引き継ぐ。任意の姿勢/複合接触に対しNormal*Depthの一度の適用で完全分離する最小並進ベクトルは保証しない。後続GR07の移動処理は複数接触と反復補正を扱い、未収束を確定hitへ変えない

## レイヤーの名前の表（GR08-LAYER-TABLE）
- 名前とbit割当はAssets/Config/CollisionLayers.jsonに置く。JSONのschemaはcollision-layers.v1、layersはname（文字列）とbit（整数のビット位置）を持つ要素の配列。現在の仮の12名はDefault=0、Terrain=1、Platform=2、Player=3、Hurtbox=4、Hitbox=5、Prop=6、Animal=7、GrassInteract=8、CameraBlock=9、Trigger=10、Perception=11（数値はbit位置）
- CoreのPhysicsLayerTableは表の型とJSON読み込み、Defaultだけを持ち、ゲーム固有名はデータで決める。取り込み設定などToolsからも同じ表を読めるよう、読み込みをCoreに置く
- Defaultはbit 0で必須。名前・bitの重複、0〜31の範囲外や整数以外のbit、空の名前は不正。未知のフィールドは無視する。LoadFromJsonは全体の検査に成功した場合だけ表を置換し、失敗時はfalseを返して前の表を保ち、例外を呼び出し元へ出さない
- TryGetLayerMaskは名前から1ビット（1u << bit）を取得し、TryBuildMaskは名前の列を論理和する。未知の名前があればfalseを返して出力を変えず、0や全bitへ黙って置き換えない。空の列は有効なマスク0として成功する
- GameApplicationHandlerはOnInitializeでGamePhysicsLayers経由で表を読み、m_PhysicsLayersに保持する。読み込みに失敗した場合は警告を出し、Defaultだけの表で起動を続ける
- 既存コライダーの既定Layer=1・Mask=全bitとクエリの結果は変えない。使う側のカメラの遮蔽・攻撃判定・知覚・取り込み設定の書き換えは各段階で行う
- 2026-11-03にWindowsのDebugでPhysicsLayerTableTest・PhysicsQueryTypesTest・SceneQueryPhysicsFacadeTest・SceneQueryRaycastTestを実行し、4本すべてが通った（終了コード0）

## 足の接地の問い合わせ（GR14）
- 公開ヘッダは `Library/Core/Public/Animation/GroundQuery.h`、名前空間は `NorvesLib::Core::Animation`。`EGroundQueryStatus` は `Hit`・`NoHit`・`NotReady`・`WrongThread`・`Unavailable`・`TooSteep` を持つ。`GroundHit` は `Point`・`Normal`・`Distance`・`Status`、`GroundProbe` は `OriginAbove`・`MaxDown`・`Result` を持つ
- `IGroundQuery::Query(originAbove, maxDown, out)` は `originAbove` から真下（-Y）へ `maxDown` まで問い合わせる。`IGroundQuery::QueryBatch(Span<GroundProbe>)` は脚の数だけの問い合わせをまとめて1回で行い、各 `GroundProbe::Result` に結果を返す
- `PhysicsGroundQuerySettings` は `LayerMask`・`MaxSlopeDeg`（既定50度）・`IgnoreBodies[4]`・`IgnoreColliders[4]` を持つ。レイヤーの名前は企画で未定のため、地面とみなすマスクの値は `PhysicsGroundQuerySettings::LayerMask` で受ける
- `PhysicsGroundQuery` は Core に置き、Physics モジュールには依存しない。`SceneQuery::ExecuteQuery` / `ExecuteBatch` で `RaycastClosest`（`MaxHits=1`）を使い、`PhysicsQueryFilter` に `LayerMask` と除外対象の Body・Collider を渡す。自分の Body は `IgnoreBodies` に指定し、トリガーは常に `Exclude` とする
- 物理問い合わせの結果は `Success` → `Hit`、`NoHit` → `NoHit`、`NotReady` → `NotReady`、`WrongThread` → `WrongThread` と写す。それ以外（`Unavailable`・`InvalidArgument`・`IterationLimit` など）は `Unavailable` に写す。有限でない入力や `maxDown <= 0` は物理問い合わせを出さず `Unavailable` とする。バッチ全体が非 `Success` なら、問うた全件をその結果の写しにする
- 当たりの法線と +Y のなす角が `MaxSlopeDeg` を超える場合は `TooSteep` とし、`Point`・`Normal`・`Distance` は当たりの値で埋める
- `Hit`・`TooSteep` の `Normal` は単位長に正規化して返す。始点が形状の内側などで、物理側の法線が長さ0か有限でない当たり、または点・距離が有限でない当たりは `Unavailable` とし、`Point`・`Normal`・`Distance` を0にする
- `PhysicsGroundQuery` は参照する `SceneQuery` の寿命を所有しない。`SceneQuery` と、それを所有する Engine / World より長く生かさない。利用は GameThread 専用とする
- 姿勢は PoseFinalize の群で確定し、その後に固定ステップが回る（群の順序は `Docs/Architecture/TickStages.md`）。足 IK が読むのは前の固定ステップで公開されたスナップショットで、最大1固定ステップ古い。同じフレームで動いた物体は次の固定ステップまで反映されない
- 地形（G5 の GR38）は同じ `IGroundQuery` の別実装として差し込む。物理の実装は地形を知らない
- Box の20度の斜面と3段の階段に対する接地の問い合わせは、高さの許容誤差は 1e-3 m、法線方向は0.5度を目安とする。`LayerMask` で別レイヤーを除き、トリガー・自分の Body も除外する。固定ステップ前の `NotReady`・別スレッドの `WrongThread`・地面の外の `NoHit`・急な面の `TooSteep` を区別する

## 親の休眠と物理の寿命（GR41）
コライダー・RigidBody の有効性は所有者の `Entity::IsActiveInHierarchy()` で決まり、祖先のどれかを `SetActive(false)` にするか破棄予約すると、次の固定ステップで作業用・公開のブロードフェーズ、クエリ、接触から外れる。
trigger に重なっていた子は、休眠で `OverlapEnd` が1回出て、親を戻すと `OverlapBegin` が1回出る。ゲーム側の受け手は「休眠でも End が来る」と読む。

## コライダーの表面（GR115）

`ColliderComponent` は `Initialize` で登録するとき、`SetSurface` で名前を設定したとき、シーン編集などで `SurfaceName` を適用したとき（`OnPropertyApplied`）に名前を解決する。登録簿の改訂後は、最初の `StepFixed` または `RefreshDynamicSnapshot` で解決し直す。
`BuildBroadphase` は解決済みの値を proxy の `Surface` に、名前の指定の有無を `bHasSurface` に写す。物理クエリは次の公開から新しい表面を返し、`GetColliderSurface` は同じ公開スナップショットから明示された表面を返す。
形状の署名が一致して静的な木を共有するときも、表面は毎回の proxy から読む。

Entity を持たない静的コライダーでは、物理モジュールが `StaticColliderDesc::SurfaceName` を保持し、チャンクの適用時と登録簿の改訂を検出したときに解決する。改訂後も `ColliderHandle` は同じ。名前が空なら `Surface`（登録簿の添字）と `bHasSurface` を使う。静的 payload（`norves.static-colliders.v1`）の `"surface"` は、文字列なら登録簿の名前、整数（0〜255）なら地形の層番号を指定する。層番号は結果の `uint8_t SurfaceId` にだけ写す。

接触イベントの `Hit` と `OverlapBegin` は今のステップの proxy の表面を返す。`OverlapEnd` は、今のステップに proxy がある側は現在の表面、取り除かれた側は最後に重なっていたときの表面を返す。
名前の保存と再解決、明示なしと `Default` の扱いは[表面の語彙と照会の契約](SurfaceContract.md)に従う。

## 衝突形状の資産を載せる(GR81)

`LoadCollisionAsset` で読み込んだ `CollisionAssetResource` を、ゲームスレッドで `ColliderSetBuilder::Apply(root, asset, options)` に渡す。取り込み時の拡大は形に含まれているので、`Entity` に同じ拡大をもう一度かけない。

`GetShapes()` の 0 番は `root` 自身の `ColliderComponent` に載せ、残りは形ごとに子の `Entity` を作る。子の局所変換は単位変換のままにして、形の位置と回転はコライダーの局所姿勢に設定する。これで `root` の拡大率が軸ごとに違っても、すべての形に同じ計算を適用できる。子は `root` のコライダーから表面の名前と番号を引き継ぐ。

`ColliderSetOptions` の `Layer`、`Mask`、`UserData` は全コライダーに共通で、既定値は順に `DefaultPhysicsLayer`、`AllPhysicsLayers`、`0`。問い合わせで子に当たると、結果の `Entity` はその子になる。持ち主は `UserData` か子の親で見分ける。

剛体の種類は `Apply` の前に決め、変更したら `Apply` し直す。動的な剛体に載せられる形は 1 つだけ。`root` の剛体がキネマティックなら、子にもキネマティックの剛体を付ける。静的な剛体の場合と剛体がない場合は子に剛体を付けない。
`CharacterBodyComponent` などで自分を動かすキネマティックの `Entity` に複数の形を載せるときは、マスクから自分のレイヤーを外す。移動時の問い合わせで自分のコライダーと剛体を除外しても、子は除外されない。

凸包は資産の頂点と平面から作る。1 つの凸包で頂点が 64 個を超えるか、平面が 124 枚を超えると、`Apply` は警告 `COLLISION_CONVEX_LIMIT_EXCEEDED` を出して `InvalidShape` を返す。取り込みの設定で凸包の頂点数を 64 以下にして焼き直す。上限内でも凸包を作れない場合は警告を出さずに `InvalidShape` を返す。

骨ごとの形は載せず、骨ごとの形しかない資産では `NoShapes` を返す。

`Apply` が失敗した場合は元の当たりを保つ。もう一度呼んで成功すると、`root` のコライダーを再利用し、前回の子を取り除いて形を載せ替える。子はシーンに保存されないため、シーンを読み込むたびに `Apply` を呼ぶ。

`ColliderSetBuilder::Remove(root)` もゲームスレッドで呼ぶ。生成した子を削除し、`root` のコライダーを無効にする。**一度も `Apply` していない `Entity` でも、手動で付けたコライダーが無効になる。**

## 凸包のコライダー(GR81)

`Math::ConvexHull::Create` に局所座標の頂点（最大 64 個）と各面を表す平面（最大 124 枚）をすべて渡す。面が抜けていても作成に成功することがあり、レイの判定と頂点を使う判定が食い違う。作成した凸包は `TSharedPtr<const Math::ConvexHull>` で共有し、内容を変更しない。

`Entity` には `ColliderComponent::SetConvex(hull)` で設定する。`Entity` を持たない静的コライダーは `StaticColliderDesc::Shape` を `EStaticColliderShape::Convex` にし、`StaticColliderDesc::Convex` に同じ共有ポインタを入れる。静的な payload（`norves.static-colliders.v1`）には凸包を記述できない。

軸ごとの拡大率は頂点に直接掛かる。所有者の拡大率がどれか 1 軸でも 0 なら、凸包のコライダーは作れない。傾いた凸包を拡大しても、当たりは外側を包む箱にはならない。動的な剛体に載せた凸包は物理計算で平行移動するが、衝突で回転しない。

- `Raycast` は各面の平面とレイの交差を調べる。始点が凸包の内側か表面にあれば、距離は 0、法線は零ベクトルになる。
- `Overlap` と接触判定では GJK で重なりを調べ、必要に応じて EPA でめり込みの深さと向きを求める。高さ場との接触では地表の下を固体とみなし、最も深くめり込んだ 1 点を返す。
- 掃引では GJK で求めた距離をもとに、接触するまで形を少しずつ進める。
  触れずに通り過ぎる場合に `Hit` を返すのは、返す位置の隙間が許容幅以内のときに限る。
  凸包を囲む箱の中で `max(|x|, |y|, |z|)` が取る最小値を求める。
  許容幅はこの値に `RelativeTolerance` を掛けた値と `DistanceTolerance` の大きい方で、掃引の間は変わらない。
  凸包が原点から遠いほど許容幅は広がり、箱が原点を含むときは `DistanceTolerance` をそのまま使う。
  許容幅が計算誤差より小さいと、ほぼ触れている位置で接触か分離かを確定できず、離れていても `IterationLimit` を返すことがある。

凸包は問い合わせの対象にだけ使える。問い合わせる側に指定できる形は `Overlap` では球・箱・カプセル、掃引では球・カプセルに限る。
